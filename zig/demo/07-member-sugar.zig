//! demo07：`.` 取成员的两种语法糖 —— 只编译 + 反汇编，不运行。
//! 运行：zig build --build-file build.zig demo07
//!
//! Stope 本身没有对象模型：`.` 只是编译期的名字改写（OQ-11）。同一句 `a.name`
//! 按编译设置产出两种字节码，运行时怎么解释 `__obj:at:name` 这个标识符是宿主
//! 的事——编译器不校验、不报错。本 demo 不接执行器，只把两种产物打出来对照。
//!
//!   默认（Subscript）：a.name  →  a["name"]        → At(a, "name")
//!   可选（Prefix）   ：a.name  →  __obj:at:name[a] → At(__obj:at:name, a)
//!
//! 注意两种产物的 container / key 是反的：默认模式容器是 a、键是字符串；
//! 前缀模式容器是导出标识符 __obj:at:name、键是 a。这正是必须让 Compiler
//! （而不是 Parser）做降级的原因——Parser 产出的 MemberExpr 是中性的。
const std = @import("std");
const stope = @import("stope");

const SRC =
    \\a.name;
    \\a.name = 1;
    \\a.friend.name;
;
const WRITTEN_SUB =
    \\a["name"];
    \\a["name"] = 1;
    \\a["friend"]["name"];
;
const WRITTEN_PREFIX =
    \\__obj:at:name[a];
    \\__obj:at:name[a] = 1;
    \\__obj:at:name[__obj:at:friend[a]];
;

/// 编译 + 反汇编，不运行。返回是否成功。
/// 注意：std.debug.print 走 stderr；disasm 返回的字符串由 alloc 持有。
fn compileAndDump(alloc: std.mem.Allocator, title: []const u8, src: []const u8, cfg: stope.compiler.MemberAccessConfig) !bool {
    if (title.len > 0) std.debug.print("{s}\n", .{title});

    var lx = stope.Lexer.init(alloc, src);
    var ps = try stope.Parser.init(alloc, &lx);
    var tree = stope.ast.Prog.init(alloc);
    try ps.parseProgram(&tree);
    for (lx.errors.items) |e| std.debug.print("  lexer: {s}\n", .{e});
    for (ps.errors.items) |e| std.debug.print("  parser: {s}\n", .{e});

    const prog = try alloc.create(stope.program.Program);
    prog.* = stope.program.Program.init(alloc);
    var comp = try stope.Compiler.initWithMemberAccess(alloc, prog, null, cfg);
    const ok = try comp.compile(&tree, &.{});
    for (comp.errors.items) |e| std.debug.print("  compiler: {s}\n", .{e});
    if (!ok or lx.errors.items.len > 0 or ps.errors.items.len > 0) return false;

    std.debug.print("{s}", .{try stope.debug.disasm(alloc, prog, null)});
    return true;
}

pub fn main() !void {
    var arena = std.heap.ArenaAllocator.init(std.heap.page_allocator);
    defer arena.deinit();
    const alloc = arena.allocator();

    std.debug.print("源码：\n    a.name;\n    a.name = 1;\n    a.friend.name;\n", .{});

    // ---------- 1. 默认模式：降级成 ["name"] ----------
    std.debug.print("\n========== 1. 默认 Subscript：a.name → a[\"name\"] ==========\n", .{});
    if (!try compileAndDump(alloc, "", SRC, .{})) return error.CompileFailed;

    // ---------- 2. 前缀模式：降级成 __obj:at:name[a] ----------
    std.debug.print("\n========== 2. Prefix：a.name → __obj:at:name[a] ==========\n", .{});
    const prefix_cfg = stope.compiler.MemberAccessConfig{ .mode = .prefix, .prefix = "__obj:at:" };
    if (!try compileAndDump(alloc, "", SRC, prefix_cfg)) return error.CompileFailed;

    // ---------- 3. 手写等价形式：产物逐字节相同 ----------
    // 前缀是编译设置提供的：换个前缀，手写形式也要跟着换。
    std.debug.print("\n========== 3. 手写形式对照（产物应与上面逐字节相同） ==========\n", .{});
    if (!try compileAndDump(alloc, "-- a[\"name\"] 等 --", WRITTEN_SUB, .{})) return error.CompileFailed;
    if (!try compileAndDump(alloc, "-- __obj:at:name[a] 等 --", WRITTEN_PREFIX, prefix_cfg)) return error.CompileFailed;

    // ---------- 4. 自定义前缀 ----------
    std.debug.print("\n========== 4. 自定义前缀 my:at: ==========\n", .{});
    const custom_cfg = stope.compiler.MemberAccessConfig{ .mode = .prefix, .prefix = "my:at:" };
    if (!try compileAndDump(alloc, "", "a.name;", custom_cfg)) return error.CompileFailed;

    std.debug.print("\n说明：本 demo 只产出字节码，不启动 VM。前缀模式产出的 __obj:at:name\n", .{});
    std.debug.print("      是导出标识符，需宿主自行绑定；对象模型约定见 docs/object-oriented.md。\n", .{});
}
