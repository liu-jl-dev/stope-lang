//! doc_visitor.zig：STML 文档 -> 类与函数（编译 + 成员索引）。
//! 对应 cpp/demo/06-gc/DocVisitor.* 与 rust/src/bin/demo06/doc_visitor.rs。
const std = @import("std");
const stope = @import("stope");
const stml = stope.stml;
const objmod = @import("object.zig");
const classes = @import("classes.zig");
const ClassInfo = classes.ClassInfo;
const MethodInfo = classes.MethodInfo;
const FunctionInfo = classes.FunctionInfo;

pub fn visitDoc(alloc: std.mem.Allocator, root: *const stml.Element, rt: anytype) !void {
    for (root.children.items) |child| {
        if (std.mem.eql(u8, child.tag, "class")) {
            try visitClass(alloc, child, rt);
        } else if (std.mem.eql(u8, child.tag, "func")) {
            try visitFunc(alloc, child, rt);
        }
    }
}

fn visitClass(alloc: std.mem.Allocator, e: *const stml.Element, rt: anytype) !void {
    const name = e.attrs.get("name") orelse return error.MissingClassName;
    const id = rt.classes.items.len;
    try rt.class_map.put(name, id);
    var props = std.ArrayList([]const u8).empty;
    // 先收属性名（方法体编译时 self:<属性> 是隐式导出，靠名字链接）
    for (e.children.items) |c| {
        if (std.mem.eql(u8, c.tag, "property")) {
            const pname = c.attrs.get("name") orelse continue;
            try props.append(alloc, pname);
            _ = try rt.newMemberId(pname);
        }
    }
    try rt.classes.append(alloc, classes.initClass(alloc, id, name, props.items));
    const cls = &rt.classes.items[id];
    // 属性 id 登记（member_by_id 用同一 id，链接 self: 槽位时按属性名配对）
    for (cls.properties, 0..) |pname, fidx| {
        try cls.member_by_id.put(try rt.newMemberId(pname), .{ .kind = .prop, .index = fidx });
    }
    for (e.children.items) |c| {
        if (std.mem.eql(u8, c.tag, "method")) {
            const idx = cls.methods.items.len;
            const m = try compileMethod(alloc, c, e);
            try cls.methods.append(alloc, m);
            const mname = cls.methods.items[idx].name;
            if (mname.len > 0) {
                const mid = try rt.newMemberId(mname);
                try cls.member_by_id.put(mid, .{ .kind = .method, .index = idx });
            }
        } else if (std.mem.eql(u8, c.tag, "new")) {
            const idx = cls.methods.items.len;
            try cls.methods.append(alloc, try compileMethod(alloc, c, e));
            const cname = c.attrs.get("name") orelse "New";
            try cls.ctor_map.put(cname, idx);
        } else if (std.mem.eql(u8, c.tag, "delete") and cls.deconstructor_idx < 0) {
            const idx = cls.methods.items.len;
            try cls.methods.append(alloc, try compileMethod(alloc, c, e));
            cls.deconstructor_idx = @intCast(idx);
        }
    }
    // 回填 self_props：方法体里 self:<属性> 的隐式导出 -> (槽位, 字段下标)
    for (cls.methods.items) |*m| {
        var sp = std.ArrayList(MethodInfo.SelfProp).empty;
        for (cls.properties, 0..) |pname, fidx| {
            const key = try std.fmt.allocPrint(alloc, "self:{s}", .{pname});
            if (m.prog.exports.get(key)) |slot| {
                try sp.append(alloc, .{ .slot = @intCast(slot), .field = fidx });
            }
        }
        m.self_props = try sp.toOwnedSlice(alloc);
    }
}

fn visitFunc(alloc: std.mem.Allocator, e: *const stml.Element, rt: anytype) !void {
    const name = e.attrs.get("name") orelse return error.MissingFuncName;
    const prog = try compile(alloc, e.text, attrsParams(e));
    try rt.functions.append(alloc, .{ .name = name, .prog = prog });
}

fn attrsParams(e: *const stml.Element) []const []const u8 {
    _ = e;
    return &.{}; // 本 demo 的 main 无参；形参机制由 MethodInfo.param_slots 承载
}

fn compileMethod(alloc: std.mem.Allocator, e: *const stml.Element, cls: *const stml.Element) !MethodInfo {
    _ = cls;
    const name = e.attrs.get("name") orelse "";
    var params = std.ArrayList([]const u8).empty;
    if (e.attrs.get("params")) |ps| {
        var it = std.mem.tokenizeAny(u8, ps, " \t");
        while (it.next()) |p| try params.append(alloc, p);
    }
    const prog = try compile(alloc, e.text, params.items);
    var slots = std.ArrayList(i32).empty;
    for (params.items) |p| {
        if (prog.exports.get(p)) |slot| try slots.append(alloc, @intCast(slot));
    }
    return .{
        .name = name,
        .prog = prog,
        .self_props = &.{},
        .param_slots = try slots.toOwnedSlice(alloc),
    };
}

fn compile(alloc: std.mem.Allocator, src: []const u8, pre_exports: []const []const u8) !*const stope.program.Program {
    var lx = stope.Lexer.init(alloc, src);
    var ps = try stope.Parser.init(alloc, &lx);
    var tree = stope.ast.Prog.init(alloc);
    try ps.parseProgram(&tree);
    if (ps.errors.items.len > 0) {
        for (ps.errors.items) |er| std.debug.print("parse: {s}\n", .{er});
        return error.ParseFailed;
    }
    const prog = try alloc.create(stope.program.Program);
    prog.* = stope.program.Program.init(alloc);
    var comp = try stope.Compiler.init(alloc, prog, null);
    if (!try comp.compile(&tree, pre_exports)) {
        for (comp.errors.items) |er| std.debug.print("compile: {s}\n", .{er});
        return error.CompileFailed;
    }
    return prog;
}
