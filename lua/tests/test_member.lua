-- test_member.lua —— `.` 取成员的本地断言（不进共享 golden）。
-- 默认 Subscript 产物须与手写 `["m"]` 逐字节一致；Prefix 产物须与
-- 手写 `__obj:at:m[a]` 逐字节一致。

local stope = require("stope")
local golden = require("tests.golden")
local test_parser = require("tests.test_parser")
local CFG = test_parser.CFG

local function compile(src, member_access)
    local lx = stope.Lexer.new(src)
    local ps = stope.Parser.new(lx, CFG)
    local tree = stope.AST.Prog()
    ps:parse_program(tree)
    local prog = stope.Program.new()
    local c = stope.Compiler.new(CFG, member_access)
    local rc = c:compile(tree, prog, {})
    return {
        out = golden.dump_program(prog, CFG),
        tree = tree,
        rc = rc,
        perrs = ps.errors,
        cerrs = c.errors,
    }
end

local function prefix_cfg()
    local cfg = stope.compiler.MemberAccessConfig.new()
    cfg.mode = stope.compiler.MemberAccessConfig.Mode.Prefix
    return cfg
end

local function run(rep)
    -- 默认 Subscript
    local a = compile("a.m;")
    local b = compile("a[\"m\"];")
    rep:check_int("M-01", "语法错误", 0, #a.perrs)
    rep:check_int("M-01", "编译错误", 0, #a.cerrs)
    rep:check("M-01", "a.m ≡ a[\"m\"]", b.out, a.out)

    local a2 = compile("a.m = 1;")
    local b2 = compile("a[\"m\"] = 1;")
    rep:check("M-02", "a.m = 1 ≡ a[\"m\"] = 1", b2.out, a2.out)

    -- Prefix
    local p = compile("a.m;", prefix_cfg())
    local h = compile("__obj:at:m[a];")
    rep:check_int("M-03", "语法错误", 0, #p.perrs)
    rep:check_int("M-03", "编译错误", 0, #p.cerrs)
    rep:check("M-03", "Prefix a.m ≡ __obj:at:m[a]", h.out, p.out)

    local p2 = compile("a.m = 1;", prefix_cfg())
    local h2 = compile("__obj:at:m[a] = 1;")
    rep:check("M-04", "Prefix a.m = 1 ≡ __obj:at:m[a] = 1", h2.out, p2.out)

    -- SHAPE 与 golden.txt F-19..F-23 逐字一致
    local shapes = {
        { "M-05", "a.m;", "ExprStmt(Member(Ident(a); m))" },
        { "M-06", "a.b.c;", "ExprStmt(Member(Member(Ident(a); b); c))" },
        { "M-07", "a:b.c;", "ExprStmt(Member(Ident(a:b); c))" },
        { "M-08", "a.b:c;", "ExprStmt(Member(Ident(a); b:c))" },
        { "M-09", "a.m = 1;", "Assign(Member(Ident(a); m), Int(1))" },
    }
    for _, case in ipairs(shapes) do
        rep:check(case[1], "SHAPE", case[3], stope.ast.shape_prog(compile(case[2]).tree))
    end

    -- defer 载荷会重编译同一棵树：临时节点不能消费原 AST
    local lx = stope.Lexer.new("defer a.m;")
    local ps = stope.Parser.new(lx, CFG)
    local tree = stope.AST.Prog()
    ps:parse_program(tree)
    rep:check_int("M-10", "语法错误", 0, #ps.errors)
    local c = stope.Compiler.new(CFG, prefix_cfg())
    local prog1, prog2 = stope.Program.new(), stope.Program.new()
    c:compile(tree, prog1, {})
    c:compile(tree, prog2, {})
    rep:check("M-10", "两次编译产物一致",
        golden.dump_program(prog1, CFG), golden.dump_program(prog2, CFG))
end

return { run = run }
