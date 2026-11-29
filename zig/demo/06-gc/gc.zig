//! gc.zig：宿主侧对象分配器 —— 引用计数 + 标记清除。
//!
//! 对应 cpp/demo/06-gc/ObjectAllocator 与 rust/src/bin/demo06/gc.rs。
//! 语义要点（与 C++/Rust 一致）：
//!   * VM 对 Handle 的复制不通知宿主（BasicVM 的缝），所以「栈/变量里此刻有
//!     哪些 Handle」只能靠扫描得知。ref_count = 字段引用（精确维护）+ 根引用
//!     （安全点同步）。
//!   * 安全点 = 每个 obj:* 开口入口 + collect 入口：扫描全部在册帧的
//!     variables/stack/returns，先加后删——删除触发的级联发生在刚扫完、根集合
//!     新鲜的瞬间，归零必然意味着 VM 侧再无 Handle，立即释放才可靠。
//!   * 循环引用计数收不走，靠标记清除在帧边界裁决。
//!
//! ★ Zig 差异：对象由 arena 统一分配，判死 = 跑 <delete> + 摘链 + 清字段；
//!   内存不在判死时单独 free（对齐 Rust 的 Rc 模型——判死时机确定，内存随后
//!   随 arena 一起回收）。这样避免手动 free 与悬空 Handle 的地址复用问题。

const std = @import("std");
const objmod = @import("object.zig");
const Object = objmod.Object;
const Value = objmod.Value;

pub const FreeHook = *const fn (ctx: ?*anyopaque, o: *Object) anyerror!void;

pub const Allocator = struct {
    alloc: std.mem.Allocator,
    anchor: *Object, // 链表哨兵（class_id = maxInt，不占业务编号）
    next_id: u64 = 1,
    root_count_: usize = 0, // 在册根对象数（诊断用）
    alive: usize = 0,
    max_nodes: usize = 0, // 0 = 不限
    collecting: bool = false,
    last_freed: usize = 0,

    on_free: ?FreeHook = null,
    free_ctx: ?*anyopaque = null,

    pub fn init(alloc: std.mem.Allocator) !Allocator {
        const anchor = try alloc.create(Object);
        anchor.* = .{
            .self_id = 0,
            .class_id = std.math.maxInt(usize),
            .fields = &.{},
            .gc_prev = anchor,
            .gc_next = anchor,
            .ref_count = 1,
        };
        return .{
            .alloc = alloc,
            .anchor = anchor,
        };
    }

    fn isAnchor(self: *Allocator, o: *Object) bool {
        return o == self.anchor;
    }

    /// 新对象挂到链尾。根集合由调用方在安全点扫出（max_nodes 触发的 collect 复用）。
    pub fn newObject(self: *Allocator) !Value {
        // 上限检查：C++/Rust 版会先 collect 再判断（gc 有机会救）；Zig demo 把
        // 裁决点收敛到帧边界的 collect（见 main.zig），构造开口只做硬上限报错。
        if (self.max_nodes != 0 and self.alive >= self.max_nodes) return error.TooManyNodes;
        const o = try self.alloc.create(Object);
        o.* = .{
            .self_id = self.next_id,
            .class_id = std.math.maxInt(usize), // 调用方改写
            .fields = &.{},
            .gc_prev = self.anchor.gc_prev,
            .gc_next = self.anchor,
            .ref_count = 0,
        };
        self.next_id += 1;
        self.anchor.gc_prev.?.gc_next = o;
        self.anchor.gc_prev = o;
        self.alive += 1;
        return objmod.objectValue(self.alloc, o);
    }

    fn addRef(self: *Allocator, v: Value) void {
        _ = self;
        const o = objmod.objOf(v) orelse return;
        if (!o.dead) o.ref_count += 1;
    }

    fn delRef(self: *Allocator, v: Value) !void {
        const o = objmod.objOf(v) orelse return;
        if (o.dead) return;
        o.ref_count -= 1;
        if (o.ref_count < 1) try self.freeNow(o);
    }

    /// 字段写入：旧引用先减（可能级联），再挂新引用。
    pub fn setField(self: *Allocator, o: *Object, idx: usize, v: Value) !void {
        const old = o.fields[idx];
        try self.delRef(old);
        o.fields[idx] = v;
        self.addRef(v);
    }

    /// 判死：跑 <delete>（字段还完整可读）-> 递减子字段引用（级联）-> 摘链。
    fn freeNow(self: *Allocator, o: *Object) !void {
        if (o.dead) return;
        o.dead = true;
        if (self.on_free) |hook| try hook(self.free_ctx, o);
        const fields = o.fields;
        o.fields = &.{};
        for (fields) |v| {
            const child = objmod.objOf(v) orelse continue;
            if (child.dead) continue;
            child.ref_count -= 1;
            if (child.ref_count < 1) try self.freeNow(child);
        }
        self.unlink(o);
        self.alive -= 1;
    }

    fn unlink(_: *Allocator, o: *Object) void {
        if (o.gc_prev) |p| p.gc_next = o.gc_next;
        if (o.gc_next) |n| n.gc_prev = o.gc_prev;
        o.gc_prev = null;
        o.gc_next = null;
    }

    // ==================== 安全点：根同步 ====================

    /// found 是本轮扫出的根（可能重复，内部按对象指针去重）。
    /// 先加后删：顺序是「立即级联释放」可靠性的前提。
    pub fn syncRoots(self: *Allocator, found: []const *Object) !void {
        if (self.collecting) return;
        // 先加：本轮新发现的根 +1（同一对象在多个槽位出现只记一次根）。
        for (found) |o| {
            if (o.dead or o.root_mark) continue;
            o.root_mark = true;
            o.ref_count += 1;
            self.root_count_ += 1;
        }
        // 后删：上一轮的根这轮没再出现 -> -1，归零立即级联。
        var cur = self.anchor.gc_next;
        while (cur) |o| {
            if (self.isAnchor(o)) break;
            const next = o.gc_next;
            if (o.root_mark and !contains(found, o)) {
                o.root_mark = false;
                self.root_count_ -= 1;
                if (!o.dead) {
                    o.ref_count -= 1;
                    if (o.ref_count < 1) try self.freeNow(o);
                }
            }
            cur = next;
        }
    }

    // ==================== 标记清除 ====================

    /// roots 为帧边界/安全点扫出的根；返回释放数。
    pub fn collect(self: *Allocator, roots: []const *Object) !usize {
        self.collecting = true;
        defer self.collecting = false;
        var freed: usize = 0;

        // 1) 清标记 + 把根引用同步到最新（root_mark 由 syncRoots 维护）
        var cur = self.anchor.gc_next;
        while (cur) |o| {
            if (self.isAnchor(o)) break;
            o.mark = false;
            cur = o.gc_next;
        }
        // 2) 从根出发标记（根引用已在 root_mark / ref_count 里，字段是边）
        for (roots) |root| {
            if (!root.dead) try self.markFrom(root);
        }
        // 3) 扫链表：未标记的判死（先摘链，避免遍历中改链）
        var doomed = std.ArrayList(*Object).empty;
        cur = self.anchor.gc_next;
        while (cur) |o| {
            if (self.isAnchor(o)) break;
            const next = o.gc_next;
            if (!o.mark and !o.dead) try doomed.append(self.alloc, o);
            cur = next;
        }
        for (doomed.items) |o| {
            if (o.dead) continue;
            // 根集合里的对象不该被判死——防御（正常程序到不了）
            if (o.root_mark or contains(roots, o)) continue;
            try self.freeNow(o);
            freed += 1;
        }
        self.last_freed = freed;
        return freed;
    }

    fn markFrom(self: *Allocator, o: *Object) !void {
        if (o.mark or o.dead) return;
        o.mark = true;
        for (o.fields) |v| {
            if (objmod.objOf(v)) |child| try self.markFrom(child);
        }
    }

    pub fn reportAlive(self: *Allocator) void {
        std.debug.print("[gc] {d} alive, {d} root(s), last collect freed {d}\n", .{ self.alive, self.root_count_, self.last_freed });
    }
};

fn contains(list: []const *Object, o: *Object) bool {
    for (list) |x| if (x == o) return true;
    return false;
}
