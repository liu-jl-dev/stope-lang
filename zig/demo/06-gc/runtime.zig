//! runtime.zig：静态结构 + 显式帧栈 + obj:* 三开口（Handler 替换）。
//!
//! 对应 cpp/demo/06-gc/Runtime.* 与 rust/src/bin/demo06/runtime.rs + object_manager.rs。
//!
//! ★ Zig 与 C++/Rust 最大的工程差异：BasicVM 的 State 是「一个 Program 跑到底」，
//! 没有帧栈、没有 Handle 分派钩子。Zig demo 在宿主侧补这两样：
//!   * 帧栈：每个方法调用一个独立 State，压进 Runtime.frames；
//!   * Handle 三开口：替换 State.custom_ops 的 Assign(0)/Call(10)/At(11) handler，
//!     handler 经一个文件级 g_runtime 指针桥接到 Runtime（与 C++ demo 的静态
//!     指针桥接同构；BasicVM 不提供 user-data，只能这样）。
//! 库本身零改动——6 种值不变、step/run 语义不变。

const std = @import("std");
const stope = @import("stope");
const vm = stope.basic_vm;
const Value = vm.Value;

const objmod = @import("object.zig");
const Object = objmod.Object;
const Desc = objmod.Desc;
const gcmod = @import("gc.zig");
const classes = @import("classes.zig");
const ClassInfo = classes.ClassInfo;
const MethodInfo = classes.MethodInfo;
const FunctionInfo = classes.FunctionInfo;

/// 当前 Runtime：由 main 在创建后设置。custom_ops handler 无 user-data，
/// 用这个文件级指针桥接（单线程 demo，与 C++ demo 的 static 桥接等价）。
var g_runtime: ?*Runtime = null;

pub const HostBinding = struct {
    ctx: ?*anyopaque,
    func: vm.HostFn,
};

pub const Frame = struct {
    state: *vm.State,
    self_props: []const MethodInfo.SelfProp,
    self_obj: ?*Object,
    wants_return: bool,
    finished: bool = false, // Return 已写 returns / 指令流已尽
    suspended: bool = false, // 方法调用挂起中，等子帧弹栈回填后恢复
};

pub const PendingFrame = Frame;

pub const Runtime = struct {
    alloc: std.mem.Allocator,
    gca: gcmod.Allocator,

    host_funcs: std.StringHashMap(HostBinding),
    member_name_map: std.StringHashMap(i32),
    class_map: std.StringHashMap(usize),
    member_next: i32 = 0,
    functions: std.ArrayList(FunctionInfo),
    classes: std.ArrayList(ClassInfo),

    frames: std.ArrayList(Frame),
    pending: std.ArrayList(PendingFrame),
    snapshots: std.ArrayList(std.ArrayList(*Object)),
    pinned: std.ArrayList(*Object),

    had_errors: bool = false,
    in_sync_run: bool = false,

    pub fn init(alloc: std.mem.Allocator) !Runtime {
        return .{
            .alloc = alloc,
            .gca = try gcmod.Allocator.init(alloc),
            .host_funcs = std.StringHashMap(HostBinding).init(alloc),
            .member_name_map = std.StringHashMap(i32).init(alloc),
            .class_map = std.StringHashMap(usize).init(alloc),
            .functions = std.ArrayList(FunctionInfo).empty,
            .classes = std.ArrayList(ClassInfo).empty,
            .frames = std.ArrayList(Frame).empty,
            .pending = std.ArrayList(PendingFrame).empty,
            .snapshots = std.ArrayList(std.ArrayList(*Object)).empty,
            .pinned = std.ArrayList(*Object).empty,
        };
    }

    pub fn newMemberId(self: *Runtime, name: []const u8) !i32 {
        if (self.member_name_map.get(name)) |id| return id;
        const id = self.member_next;
        self.member_next += 1;
        try self.member_name_map.put(name, id);
        return id;
    }

    pub fn addHostFunction(self: *Runtime, name: []const u8, ctx: ?*anyopaque, func: vm.HostFn) !void {
        try self.host_funcs.put(name, .{ .ctx = ctx, .func = func });
    }

    // ============ 根扫描 ============

    fn scanValue(list: *std.ArrayList(*Object), alloc: std.mem.Allocator, v: Value) !void {
        if (objmod.objOf(v)) |o| try list.append(alloc, o);
    }

    fn scanState(self: *Runtime, s: *const vm.State) !std.ArrayList(*Object) {
        var out = std.ArrayList(*Object).empty;
        for (s.variables) |v| try scanValue(&out, self.alloc, v);
        for (s.stack.items) |v| try scanValue(&out, self.alloc, v);
        for (s.returns.items) |v| try scanValue(&out, self.alloc, v);
        return out;
    }

    /// 安全点根集合 = 当前 State + 挂起帧快照 + pinned 对象。
    pub fn gatherRoots(self: *Runtime, current: ?*const vm.State) !std.ArrayList(*Object) {
        var out = std.ArrayList(*Object).empty;
        if (current) |s| {
            const one = try self.scanState(s);
            try out.appendSlice(self.alloc, one.items);
        }
        for (self.snapshots.items) |snap| try out.appendSlice(self.alloc, snap.items);
        for (self.pinned.items) |o| try out.append(self.alloc, o);
        return out;
    }

    /// 帧边界根集合（没有正在执行的 State）：栈顶帧直扫 + 快照 + pinned。
    pub fn boundaryRoots(self: *Runtime) !std.ArrayList(*Object) {
        var out = std.ArrayList(*Object).empty;
        if (self.frames.items.len > 0) {
            const one = try self.scanState(self.frames.items[self.frames.items.len - 1].state);
            try out.appendSlice(self.alloc, one.items);
        }
        for (self.snapshots.items) |snap| try out.appendSlice(self.alloc, snap.items);
        for (self.pinned.items) |o| try out.append(self.alloc, o);
        return out;
    }

    fn safePoint(self: *Runtime, s: *const vm.State) !void {
        const roots = try self.gatherRoots(s);
        try self.gca.syncRoots(roots.items);
    }

    // ============ obj:* 三开口 ============

    /// obj:<名>[p] -> 绑定描述符（每次新建，不去重）。
    fn at(self: *Runtime, s: *vm.State, handle: Value, key: Value) !Value {
        try self.safePoint(s);
        const d = objmod.descOf(handle) orelse {
            try s.addError("no implement for container type. ");
            return .null_;
        };
        if (d.is_ctor or d.obj != null) {
            try s.addError("no implement for container type. ");
            return .null_;
        }
        const o = objmod.objOf(key) orelse {
            try s.addError("not an object. ");
            return .null_;
        };
        return objmod.newMemberDesc(self.alloc, d.member_id, o);
    }

    /// obj:<属性>[p] = v -> 写字段（旧值减引用可级联）。
    fn assign(self: *Runtime, s: *vm.State, handle: Value, value: Value) !void {
        try self.safePoint(s);
        const d = objmod.descOf(handle) orelse {
            try s.addError("not assignable. ");
            return;
        };
        if (d.is_ctor or d.obj == null) {
            try s.addError("not assignable. ");
            return;
        }
        const o = d.obj.?;
        if (o.dead) {
            try s.addError("use after gc. ");
            return;
        }
        const cls = &self.classes.items[o.class_id];
        const mr = cls.member_by_id.get(d.member_id) orelse {
            try s.addError("not assignable. ");
            return;
        };
        if (mr.kind != .prop) {
            try s.addError("not assignable. ");
            return;
        }
        try self.gca.setField(o, mr.index, value);
    }

    /// obj:<方法>[p](...) / Person:New(...) -> 方法调用 / 构造。
    fn call(self: *Runtime, s: *vm.State, handle: Value, argv: []const Value) !Value {
        try self.safePoint(s);
        const d = objmod.descOf(handle) orelse {
            try s.addError("\"Call\" can only call a function. ");
            return .null_;
        };
        if (d.is_ctor) {
            const roots = try self.gatherRoots(s);
            const obj_value = self.gca.newObject() catch {
                try s.addError("too many gc nodes. ");
                return .null_;
            };
            const o = objmod.objOf(obj_value).?;
            o.class_id = d.cls_id;
            const cls = &self.classes.items[d.cls_id];
            const fields = try self.alloc.alloc(Value, cls.properties.len);
            for (fields) |*f| f.* = .null_;
            o.fields = fields;
            const m = &cls.methods.items[d.ctor_idx];
            if (self.in_sync_run) {
                _ = try self.invokeMethod(m, o, argv, roots.items);
            } else {
                try self.stageFrame(m, o, argv, roots, false);
            }
            return obj_value;
        }
        const o = d.obj orelse {
            try s.addError("method not bound. ");
            return .null_;
        };
        if (o.dead) {
            try s.addError("use after gc. ");
            return .null_;
        }
        const cls = &self.classes.items[o.class_id];
        const mr = cls.member_by_id.get(d.member_id) orelse {
            try s.addError("no method. ");
            return .null_;
        };
        if (mr.kind != .method) {
            try s.addError("\"Call\" can only call a function. ");
            return .null_;
        }
        const m = &cls.methods.items[mr.index];
        if (self.in_sync_run) {
            return self.invokeMethod(m, o, argv, &.{});
        }
        const roots = try self.gatherRoots(s);
        try self.stageFrame(m, o, argv, roots, true);
        return .null_; // 占位：帧弹出时回填
    }

    // ============ 帧装配与驱动 ============

    fn newState(self: *Runtime, prog: *const stope.program.Program) !*vm.State {
        const s = try self.alloc.create(vm.State);
        s.* = try vm.State.init(self.alloc, prog);
        // 替换三个 Handle 开口；Return 保持默认（opReturn 会设 i = len）
        try s.custom_ops.put(0, hostAssign);
        try s.custom_ops.put(10, hostCall);
        try s.custom_ops.put(11, hostAt);
        return s;
    }

    fn bindExports(self: *Runtime, s: *vm.State, prog: *const stope.program.Program, o: ?*Object, argv: []const Value, params: []const i32) ![]MethodInfo.SelfProp {
        var self_props = std.ArrayList(MethodInfo.SelfProp).empty;
        // 宿主函数
        var hit = self.host_funcs.iterator();
        while (hit.next()) |ent| {
            if (prog.exports.get(ent.key_ptr.*)) |slot| {
                s.variables[@intCast(slot)] = .{ .host_fn = .{ .ctx = ent.value_ptr.ctx, .func = ent.value_ptr.func } };
            }
        }
        // self:<属性> —— 从对象字段拷贝进槽位，弹帧时写回
        if (o) |obj| {
            const cls = &self.classes.items[obj.class_id];
            for (cls.properties, 0..) |pname, fidx| {
                const key = try std.fmt.allocPrint(self.alloc, "self:{s}", .{pname});
                if (prog.exports.get(key)) |slot| {
                    s.variables[@intCast(slot)] = obj.fields[fidx];
                    try self_props.append(self.alloc, .{ .slot = slot, .field = fidx });
                }
            }
            var mit = cls.member_by_id.iterator();
            while (mit.next()) |ent| {
                if (ent.value_ptr.kind != .method) continue;
                const mname = try self.memberName(ent.key_ptr.*);
                const key = try std.fmt.allocPrint(self.alloc, "self:{s}", .{mname});
                if (prog.exports.get(key)) |slot| {
                    s.variables[@intCast(slot)] = try objmod.newMemberDesc(self.alloc, ent.key_ptr.*, obj);
                }
            }
        }
        // 构造器 / obj:* 成员描述符
        for (self.classes.items) |cls| {
            var cit = cls.ctor_map.iterator();
            while (cit.next()) |ent| {
                const key = try std.fmt.allocPrint(self.alloc, "{s}:{s}", .{ cls.name, ent.key_ptr.* });
                if (prog.exports.get(key)) |slot| {
                    s.variables[@intCast(slot)] = try objmod.newCtorDesc(self.alloc, cls.id, ent.value_ptr.*);
                }
            }
            for (cls.properties) |pname| {
                const id = try self.newMemberId(pname);
                const key = try std.fmt.allocPrint(self.alloc, "obj:{s}", .{pname});
                if (prog.exports.get(key)) |slot| {
                    s.variables[@intCast(slot)] = try objmod.newMemberDesc(self.alloc, id, null);
                }
            }
            for (cls.methods.items) |m| {
                if (m.name.len == 0 or cls.ctor_map.contains(m.name)) continue;
                const id = try self.newMemberId(m.name);
                const key = try std.fmt.allocPrint(self.alloc, "obj:{s}", .{m.name});
                if (prog.exports.get(key)) |slot| {
                    s.variables[@intCast(slot)] = try objmod.newMemberDesc(self.alloc, id, null);
                }
            }
        }
        // 形参
        for (params, 0..) |slot, i| {
            if (i < argv.len) s.variables[@intCast(slot)] = argv[i];
        }
        return self_props.toOwnedSlice(self.alloc);
    }

    fn memberName(self: *Runtime, id: i32) ![]const u8 {
        var it = self.member_name_map.iterator();
        while (it.next()) |ent| if (ent.value_ptr.* == id) return ent.key_ptr.*;
        return error.UnknownMember;
    }

    fn stageFrame(self: *Runtime, m: *const MethodInfo, o: *Object, argv: []const Value, roots: std.ArrayList(*Object), wants_return: bool) !void {
        const s = try self.newState(m.prog);
        const self_props = try self.bindExports(s, m.prog, o, argv, m.param_slots);
        try self.pinned.append(self.alloc, o);
        try self.snapshots.append(self.alloc, roots);
        try self.pending.append(self.alloc, .{
            .state = s,
            .self_props = self_props,
            .self_obj = o,
            .wants_return = wants_return,
        });
    }

    fn drainPending(self: *Runtime) !void {
        if (self.pending.items.len == 0) return;
        try self.frames.appendSlice(self.alloc, self.pending.items);
        self.pending.clearRetainingCapacity();
    }

    pub fn pushEntryFrame(self: *Runtime, entry: *const FunctionInfo) !void {
        const s = try self.newState(entry.prog);
        _ = try self.bindExports(s, entry.prog, null, &.{}, &.{});
        try self.frames.append(self.alloc, .{
            .state = s,
            .self_props = &.{},
            .self_obj = null,
            .wants_return = false,
        });
    }

    fn finishTopFrame(self: *Runtime) !void {
        const f = self.frames.pop().?;
        for (f.state.errors.items) |e| {
            std.debug.print("  vm: {s}\n", .{e});
            self.had_errors = true;
        }
        if (f.self_obj == null) return;
        _ = self.pinned.pop();
        _ = self.snapshots.pop();
        const o = f.self_obj.?;
        for (f.self_props) |sp| {
            try self.gca.setField(o, sp.field, f.state.variables[@intCast(sp.slot)]);
        }
        if (f.wants_return and f.state.returns.items.len > 0) {
            if (self.frames.items.len > 0) {
                const caller = &self.frames.items[self.frames.items.len - 1];
                if (caller.state.stack.items.len > 0) {
                    caller.state.stack.items[caller.state.stack.items.len - 1] = f.state.returns.items[0];
                }
            }
        }
        // 恢复调用方帧（它在 Call 处挂起，现在返回值已回填）
        if (self.frames.items.len > 0) {
            self.frames.items[self.frames.items.len - 1].suspended = false;
        }
    }

    pub fn runSteps(self: *Runtime, max_steps: usize) !bool {
        var steps = max_steps;
        while (steps > 0) {
            if (self.frames.items.len == 0) return false;
            const top = &self.frames.items[self.frames.items.len - 1];
            if (top.suspended) {
                // 挂起的调用方帧：子帧还在栈顶，不该被调度——直接返回 false
                // 让本轮 runSteps 结束；下一次调用会从新栈顶（子帧）继续。
                return true;
            }
            const n = top.state.prog.opcodes.items.len;
            if (top.finished or top.state.i >= n) {
                try self.finishTopFrame();
                continue;
            }
            _ = try top.state.step();
            try self.drainPending(); // step 后借用的 top 已失效，不能再用
            if (self.frames.items.len > 0 and self.frames.items[self.frames.items.len - 1].state.errors.items.len > 0) {
                try self.finishTopFrame();
                continue;
            }
            steps -= 1;
        }
        return self.frames.items.len > 0;
    }

    pub fn runAll(self: *Runtime) !void {
        while (try self.runSteps(std.math.maxInt(usize))) {}
    }

    /// <delete> 同步旁路：级联/sweep 中间不能让出执行权。
    fn invokeMethod(self: *Runtime, m: *const MethodInfo, o: *Object, argv: []const Value, caller_roots: []const *Object) !Value {
        const s = try self.newState(m.prog);
        const self_props = try self.bindExports(s, m.prog, o, argv, m.param_slots);
        try self.pinned.append(self.alloc, o);
        var snap = std.ArrayList(*Object).empty;
        try snap.appendSlice(self.alloc, caller_roots);
        try self.snapshots.append(self.alloc, snap);
        self.in_sync_run = true;
        _ = try s.run();
        self.in_sync_run = false;
        _ = self.snapshots.pop();
        _ = self.pinned.pop();
        for (s.errors.items) |e| {
            std.debug.print("  vm: {s}\n", .{e});
            self.had_errors = true;
        }
        for (self_props) |sp| try self.gca.setField(o, sp.field, s.variables[@intCast(sp.slot)]);
        return if (s.returns.items.len > 0) s.returns.items[0] else .null_;
    }

    pub fn runDestructor(self: *Runtime, o: *Object) !void {
        const cls = &self.classes.items[o.class_id];
        if (cls.deconstructor_idx >= 0) {
            _ = try self.invokeMethod(&cls.methods.items[@intCast(cls.deconstructor_idx)], o, &.{}, &.{});
        }
    }

    pub fn reportLive(self: *Runtime) void {
        self.gca.reportAlive();
        if (self.gca.root_count_ == 0) {
            std.debug.print("[gc] no roots: everything reachable has been freed\n", .{});
        } else {
            std.debug.print("[gc] roots keep {d} object(s) alive\n", .{self.gca.root_count_});
        }
    }

    pub fn activate(self: *Runtime) void {
        g_runtime = self;
    }
};

// ==================== custom_ops 的三个 Handler ====================

fn operand(s: *vm.State) i32 {
    const raw = s.prog.opcodes.items[s.i + 1];
    s.i += 1; // 消费操作数（对齐 State.readOperand）
    return @as(i16, @bitCast(raw));
}

fn hostAssign(s: *vm.State) anyerror!void {
    const rt = g_runtime orelse return;
    if (s.stack.items.len < 2) return s.addError("stack underflow. ");
    const target = s.stack.items[s.stack.items.len - 2];
    const val = s.stack.items[s.stack.items.len - 1];
    if (target == .identifier) {
        s.variables[@intCast(target.identifier)] = val;
        _ = s.stack.pop();
        _ = s.stack.pop();
    } else if (objmod.descOf(target) != null) {
        try rt.assign(s, target, val);
        _ = s.stack.pop();
        _ = s.stack.pop();
    } else {
        try s.addError("no implement for value type. ");
    }
}

fn hostAt(s: *vm.State) anyerror!void {
    const rt = g_runtime orelse return;
    const key_num = operand(s);
    if (key_num != 1) return s.addError("no implement for key num != 1. ");
    const container = s.stack.items[s.stack.items.len - 2];
    const key = s.stack.items[s.stack.items.len - 1];
    const out = try rt.at(s, container, key);
    _ = s.stack.pop();
    _ = s.stack.pop();
    try s.stack.append(s.alloc, out);
}

fn hostCall(s: *vm.State) anyerror!void {
    const rt = g_runtime orelse return;
    const argc = operand(s);
    const callee = s.stack.items[s.stack.items.len - @as(usize, @intCast(argc + 1))];
    if (objmod.descOf(callee)) |_| {
        const argv = try s.alloc.alloc(Value, @intCast(argc));
        var k: i32 = argc;
        while (k > 0) : (k -= 1) argv[@intCast(argc - k)] = s.stack.items[s.stack.items.len - @as(usize, @intCast(k))];
        const out = try rt.call(s, callee, argv);
        var j: i32 = 0;
        while (j < argc) : (j += 1) _ = s.stack.pop();
        s.stack.items[s.stack.items.len - 1] = out;
        // 压帧标记：当前帧挂起，等子帧弹栈回填后恢复
        if (rt.pending.items.len > 0) {
            const top = &rt.frames.items[rt.frames.items.len - 1];
            top.suspended = true;
        }
        return;
    }
    if (callee == .host_fn) {
        const argv = try s.alloc.alloc(Value, @intCast(argc));
        var k: i32 = argc;
        while (k > 0) : (k -= 1) argv[@intCast(argc - k)] = s.stack.items[s.stack.items.len - @as(usize, @intCast(k))];
        const out = callee.host_fn.func(callee.host_fn.ctx, argv);
        var j: i32 = 0;
        while (j < argc) : (j += 1) _ = s.stack.pop();
        s.stack.items[s.stack.items.len - 1] = out;
        return;
    }
    try s.addError("\"Call\" can only call a function. ");
}
