//! classes.zig：文档装配期的静态结构（对应 rust demo06/classes.rs）。
const std = @import("std");
const vm = @import("stope").basic_vm;
const Value = vm.Value;

pub const MemberKind = enum { prop, method };

pub const MemberRef = struct {
    kind: MemberKind,
    index: usize, // properties 或 methods 的下标
};

pub const MethodInfo = struct {
    name: []const u8, // 空串 = <delete> 析构
    prog: *const @import("stope").program.Program,
    self_props: []const SelfProp = &.{}, // (槽位, 字段下标)
    param_slots: []const i32 = &.{}, // 形参槽位（initialize_state 用）

    pub const SelfProp = struct { slot: i32, field: usize };
};

pub const ClassInfo = struct {
    id: usize,
    name: []const u8,
    properties: []const []const u8,
    methods: std.ArrayList(MethodInfo),
    member_by_id: std.AutoHashMap(i32, MemberRef),
    ctor_map: std.StringHashMap(usize), // 构造名 -> methods 下标
    deconstructor_idx: i32 = -1,
};

pub const FunctionInfo = struct {
    name: []const u8,
    prog: *const @import("stope").program.Program,
};

pub fn initClass(alloc: std.mem.Allocator, id: usize, name: []const u8, props: []const []const u8) ClassInfo {
    return .{
        .id = id,
        .name = name,
        .properties = props,
        .methods = std.ArrayList(MethodInfo).empty,
        .member_by_id = std.AutoHashMap(i32, MemberRef).init(alloc),
        .ctor_map = std.StringHashMap(usize).init(alloc),
    };
}

pub fn fmtValue(alloc: std.mem.Allocator, v: Value) ![]const u8 {
    return vm.fmtValue(alloc, v);
}
