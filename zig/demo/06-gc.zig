//! demo06：宿主侧的垃圾回收 —— 对应 cpp/demo/06-gc.cpp 与 rust/src/bin/demo06。
//!
//! 多文件拆分（zig/demo/06-gc/）与 C++/Rust 参考实现同构：
//!   object.zig（gc 节点 + 描述符）、gc.zig（引用计数 + 标记清除）、
//!   runtime.zig（显式帧栈 + obj:* 三开口）、doc_visitor.zig（STML -> 类/函数）、
//!   classes.zig（静态结构）。本文件只留文档、装配与入口。
//!
//! 脚本语法与其它八份逐字一致：
//!   Person:New("Tom", 18)   构造（生命期归 gc，无 obj:delete）
//!   obj:friend[p] = null    字段覆盖：计数归零 -> 立即级联
//!   没有 gc 函数：裁决时机在宿主帧循环（main 每 25 帧一次 collect）。
//!
//! ★ Zig 侧的内存管理（与 C++/Rust demo 的差异，详见 docs/gc.md）：
//!   · Zig 无 GC、无 RAII 析构——对象由 arena 统一分配，判死 = 跑 <delete>
//!     + 摘链 + 清字段，内存随 arena 一起回收（对齐 Rust 的 Rc 模型）；
//!   · 描述符由 arena 分配、每次 bind 新建，不做去重；
//!   · BasicVM 的 Value.Handle 是裸宿主引用，VM 不解释、不引用计数——帧栈
//!     与 Handle 三开口全在 runtime.zig 的宿主侧实现（custom_ops 替换）。
//!
//! 运行：zig build --build-file zig/build.zig demo06 && ./zig/zig-out/bin/demo06

const std = @import("std");
const stope = @import("stope");
const vm = stope.basic_vm;
const object_mod = @import("06-gc/object.zig");
const rt_mod = @import("06-gc/runtime.zig");
const doc_visitor = @import("06-gc/doc_visitor.zig");

const DOC =
    \\<stml>
    \\<class name="Person">
    \\  <property name="name" />
    \\  <property name="age" />
    \\  <property name="friend" />
    \\  <property name="partner" />
    \\  <method name="Greet">
    \\    println("i am ", self:name, ", ", self:age, " years old.");
    \\  </method>
    \\  <method name="Age">
    \\    return self:age;
    \\  </method>
    \\  <method name="Introduce">
    \\    println("-- introducing --");
    \\    self:Greet();
    \\    println("age via self:Age() = ", self:Age());
    \\  </method>
    \\  <method name="BlockGuard">
    \\    // 块内 let 的 guard 对象：块退出不产生任何指令——值还在 variables 里，
    \\    // gc 根扫描每次都扫得到。
    \\    {
    \\      let f = Person:New("block-guard", 1);
    \\    }
    \\    println("-- block exited: nothing freed, nothing printed --");
    \\  </method>
    \\  <method name="Pair">
    \\    // 循环引用：a、b 互指，只存在于本方法的变量里。方法一返回，两个
    \\    // 槽位随栈帧销毁，引用计数停在 1 互相锁定——只能等标记清除裁决。
    \\    let a = Person:New("cycle.a", 1);
    \\    let b = Person:New("cycle.b", 2);
    \\    obj:partner[a] = b;
    \\    obj:partner[b] = a;
    \\  </method>
    \\  <new name="New" params="name age">
    \\    self:name = name;
    \\    self:age = age;
    \\  </new>
    \\  <delete>
    \\    println("[Person] deleted: ", self:name);
    \\  </delete>
    \\</class>
    \\<func name="main">
    \\  let p = Person:New("James", 18);
    \\  obj:Introduce[p]();
    \\  // 1) 引用计数级联
    \\  obj:friend[p] = Person:New("Jimmy", 1);
    \\  println("-- expect [Person] deleted: Jimmy right above --");
    \\  obj:friend[p] = null;
    \\  // 2) 循环引用：计数收不走，等帧边界 Collect
    \\  obj:Pair[p]();
    \\  println("-- expect nothing above: the pair is locked in a cycle --");
    \\  println("-- expect two [Person] deleted above at a frame-boundary collect --");
    \\  // 3) 垃圾 churn
    \\  let i = 0;
    \\  while i < 100 {
    \\    Person:New("garbage", i);
    \\    i = i + 1;
    \\  }
    \\  println("-- expect batches of deleted above: safe-point refcount + frame-boundary sweep --");
    \\</func>
    \\</stml>
;

fn printValue(alloc: std.mem.Allocator, v: vm.Value) void {
    switch (v) {
        .integer => |x| std.debug.print("{d}", .{x}),
        .float => |x| std.debug.print("{s}", .{formatFloat(alloc, x) catch "?"}),
        .string => |s| std.debug.print("{s}", .{s}),
        else => {},
    }
}

fn formatFloat(alloc: std.mem.Allocator, v: f64) ![]const u8 {
    if (v == @trunc(v)) return std.fmt.allocPrint(alloc, "{d}", .{@as(i64, @intFromFloat(v))});
    return stope.format.fmtG(alloc, v);
}

const PrintCtx = struct { alloc: std.mem.Allocator };
fn println(ctx: ?*anyopaque, argv: []const vm.Value) vm.Value {
    const alloc: std.mem.Allocator = @as(*const PrintCtx, @ptrCast(@alignCast(ctx.?))).alloc;
    for (argv) |v| printValue(alloc, v);
    std.debug.print("\n", .{});
    return .null_;
}

pub fn main() !void {
    var arena = std.heap.ArenaAllocator.init(std.heap.page_allocator);
    defer arena.deinit();
    const alloc = arena.allocator();

    var rt = try rt_mod.Runtime.init(alloc);
    rt.activate();
    try rt.addHostFunction("println", @ptrCast(@constCast(&alloc)), println);

    // 1) STML 解析
    var lx = stope.stml_lexer.Lexer.init(alloc, DOC, .Xml);
    var ps = stope.stml_parser.Parser.init(alloc, &lx);
    var root = stope.stml.Element.init(alloc);
    // 代码段标签（method/new/delete/func）的内容按 Stope 扫，其余按 Xml。
    const sf: stope.stml_parser.StateFunc = struct {
        fn f(tag: []const u8) stope.stml.LexerState {
            if (std.mem.eql(u8, tag, "method") or std.mem.eql(u8, tag, "new") or
                std.mem.eql(u8, tag, "delete") or std.mem.eql(u8, tag, "func"))
            {
                return .Stope;
            }
            return .Xml;
        }
    }.f;
    if (!try ps.parse(&root, sf)) {
        for (ps.errors.items) |e| std.debug.print("{s}\n", .{e});
        return;
    }

    // 2) 访问文档：构建类与函数
    try doc_visitor.visitDoc(alloc, &root, &rt);
    var entry: ?@import("06-gc/classes.zig").FunctionInfo = null;
    for (rt.functions.items) |f| {
        if (std.mem.eql(u8, f.name, "main")) entry = f;
    }
    if (entry == null) {
        std.debug.print("no main function\n", .{});
        return;
    }

    // 3) gc 装配：析构回调 + 上限（对齐 C++/Rust）
    rt.gca.max_nodes = 4096;
    rt.gca.on_free = struct {
        fn hook(ctx: ?*anyopaque, o: *object_mod.Object) anyerror!void {
            const r: *rt_mod.Runtime = @ptrCast(@alignCast(ctx.?));
            try r.runDestructor(o);
        }
    }.hook;
    rt.gca.free_ctx = &rt;

    try rt.pushEntryFrame(&entry.?);

    // 4) 运行：限步 25 帧，每 25 帧一次 Collect，再 runAll
    var slices: usize = 0;
    while (slices < 25 and try rt.runSteps(20)) {
        slices += 1;
        if (slices % 25 == 0) {
            const roots = try rt.boundaryRoots();
            const freed = try rt.gca.collect(roots.items);
            std.debug.print("[gc] frame slice {d}: collect freed {d}\n", .{ slices, freed });
        }
    }
    try rt.runAll();
    std.debug.print("-- {d} stepped slice(s), 20 steps each, then RunAll --\n", .{slices});
    // 入口帧弹出：根集合清空并同步（引用计数归零 -> <delete> 自动跑）
    const empty_roots: []const *object_mod.Object = &.{};
    try rt.gca.syncRoots(empty_roots);
    const roots = try rt.boundaryRoots();
    _ = try rt.gca.collect(roots.items);
    rt.reportLive();
}
