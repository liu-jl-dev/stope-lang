//! object.zig：对象模型 —— 业务对象、描述符、Handle 载荷。
//!
//! 对应 cpp/demo/06-gc/Object.hpp 与 rust/src/bin/demo06/object.rs。
//! 与 demo5（手动管理）的差异：对象头上多了 gc 字段（侵入式循环双向链表 +
//! 引用计数 + 标记位），生命期归 gc.zig 的分配器；判死时跑 <delete>。
//!
//! 对象与描述符共用一套 Handle 编码，靠内部标记区分——与 C++ 的负 classId
//! 哨兵、Rust 的 `Any` downcast 同构：demo 6 从设计上就不存在「裸指针 vs 索引
//! 混编」的问题（那是 demo 5 才有的历史包袱）。Zig 的具体做法：BasicVM 的
//! Value.Handle 是 `*anyopaque`、VM 不解释，这里装一个 tagged cell（arena 分配、
//! 地址稳定），取回时按 tag 分流成「对象」或「描述符」。

const std = @import("std");
const vm = @import("stope").basic_vm;

pub const Value = vm.Value;

/// 对象：gc 节点。fields 下标对齐 ClassInfo.properties。
pub const Object = struct {
    self_id: u64, // 诊断打印用（C++ 打指针；这里用自增 id）
    class_id: usize,
    fields: []Value,

    // ---- gc 头 ----
    gc_prev: ?*Object = null,
    gc_next: ?*Object = null,
    ref_count: i64 = 0, // 字段引用（精确）+ 根引用（安全点同步）
    mark: bool = false, // 标记清除的临时标记
    root_mark: bool = false, // 上一轮安全点是否在根集合里（根引用簿记）
    dead: bool = false,
};

/// 描述符：成员（member_id + 绑定对象）或构造器（class_id + ctor 下标）。
pub const Desc = struct {
    member_id: i32 = -1,
    obj: ?*Object = null, // 成员描述符绑定对象；构造器描述符为 null
    cls_id: usize = 0,
    ctor_idx: usize = 0,
    is_ctor: bool = false,
};

/// Handle 的载荷 cell：tagged union 让对象与描述符两套编码安全分流。
pub const Cell = union(enum) {
    object: *Object,
    desc: *Desc,
};

pub fn objectValue(alloc: std.mem.Allocator, obj: *Object) !Value {
    const cell = try alloc.create(Cell);
    cell.* = .{ .object = obj };
    return .{ .handle = .{ .data = cell } };
}

pub fn descValue(alloc: std.mem.Allocator, d: *Desc) !Value {
    const cell = try alloc.create(Cell);
    cell.* = .{ .desc = d };
    return .{ .handle = .{ .data = cell } };
}

pub fn cellOf(v: Value) ?*Cell {
    if (v != .handle) return null;
    const p: ?*anyopaque = v.handle.data;
    if (p == null) return null;
    return @ptrCast(@alignCast(p.?));
}

pub fn objOf(v: Value) ?*Object {
    const c = cellOf(v) orelse return null;
    return switch (c.*) {
        .object => |o| o,
        .desc => null,
    };
}

pub fn descOf(v: Value) ?*Desc {
    const c = cellOf(v) orelse return null;
    return switch (c.*) {
        .desc => |d| d,
        .object => null,
    };
}

pub fn newMemberDesc(alloc: std.mem.Allocator, member_id: i32, obj: ?*Object) !Value {
    const d = try alloc.create(Desc);
    d.* = .{ .member_id = member_id, .obj = obj };
    return descValue(alloc, d);
}

pub fn newCtorDesc(alloc: std.mem.Allocator, cls_id: usize, ctor_idx: usize) !Value {
    const d = try alloc.create(Desc);
    d.* = .{ .is_ctor = true, .cls_id = cls_id, .ctor_idx = ctor_idx };
    return descValue(alloc, d);
}
