-- demo 07-member-sugar.lua：`.` 取成员的两种语法糖 —— 只编译 + 反汇编，不运行。
--
-- Stope 本身没有对象模型：`.` 只是编译期的名字改写（OQ-11）。同一句 `a.name`
-- 按编译设置产出两种字节码，运行时怎么解释 `__obj:at:name` 这个标识符是宿主
-- 的事——编译器不校验、不报错。本 demo 不接执行器，只把两种产物打出来对照。
--
--   默认（Subscript）：a.name  →  a["name"]        → At(a, "name")
--   可选（Prefix）   ：a.name  →  __obj:at:name[a] → At(__obj:at:name, a)
--
-- 注意两种产物的 container / key 是**反的**：默认模式容器是 a、键是字符串；
-- 前缀模式容器是导出标识符 __obj:at:name、键是 a。这正是必须让 Compiler
-- （而不是 Parser）做降级的原因——Parser 产出的 MemberExpr 是中性的。
--
-- 前缀由编译设置提供，默认 `__obj:at:`（含尾部冒号）；宿主可用自己的前缀。
-- 两种模式与对象模型无关：不传对象模型配置也能编译，只是前缀模式产出的
-- 标识符需要宿主自己去绑定（demo05/06 演示了一种绑定方式）。
--
-- 运行：lua lua/demo/07-member-sugar.lua（任意 cwd）

-- 定位本文件，把 lua/ 挂进 package.path（任何 cwd 都能跑）
local src = debug.getinfo(1, "S").source
if string.sub(src, 1, 1) == "@" then src = string.sub(src, 2) end
src = src:gsub("\\", "/")
local demo_dir = src:match("^(.*)/[^/]+$") or "."
local root = demo_dir:match("^(.*)/demo$") or demo_dir
package.path = root .. "/?.lua;" .. root .. "/?/init.lua;" .. package.path

local stope = require("stope")

local SRC = [[
    a.name;
    a.name = 1;
    a.friend.name;
]]

--- 编译 + 反汇编，不运行。返回是否成功。
local function compile_and_dump(title, src_code, member_access)
    if title ~= "" then print(title) end
    local lexer = stope.Lexer.new(src_code)
    local parser = stope.Parser.new(lexer, nil)
    local tree = stope.AST.Prog()
    parser:parse_program(tree)
    for _, e in ipairs(lexer.errors) do print("  parser: " .. e) end
    for _, e in ipairs(parser.errors) do print("  parser: " .. e) end

    local program = stope.Program.new()
    local compiler = stope.Compiler.new(nil, member_access)
    compiler:compile(tree, program, {})
    for _, e in ipairs(compiler.errors) do print("  compiler: " .. e) end
    if #parser.errors > 0 or #compiler.errors > 0 then return false end
    io.write(stope.disasm_no_custom(program))
    return true
end

local function main()
    -- 同一份源码，两种编译设置。
    print("源码：")
    print("    a.name;")
    print("    a.name = 1;")
    print("    a.friend.name;")

    -- ---------- 1. 默认模式：降级成 ["name"] ----------
    print("\n========== 1. 默认 Subscript：a.name → a[\"name\"] ==========")
    local subscript = stope.compiler.MemberAccessConfig.new() -- mode 默认 Subscript
    if not compile_and_dump("", SRC, subscript) then os.exit(1) end

    -- ---------- 2. 前缀模式：降级成 __obj:at:name[a] ----------
    print("\n========== 2. Prefix：a.name → __obj:at:name[a] ==========")
    local prefix = stope.compiler.MemberAccessConfig.new()
    prefix.mode = stope.compiler.MemberAccessConfig.Mode.Prefix -- prefix 默认 __obj:at:
    if not compile_and_dump("", SRC, prefix) then os.exit(1) end

    -- ---------- 3. 手写等价形式：产物逐字节相同 ----------
    -- 前缀是编译设置提供的：换个前缀，手写形式也要跟着换。
    print("\n========== 3. 手写形式对照（产物应与上面逐字节相同） ==========")
    local written_sub = "a[\"name\"];\na[\"name\"] = 1;\na[\"friend\"][\"name\"];"
    if not compile_and_dump("-- a[\"name\"] 等 --", written_sub, subscript) then os.exit(1) end
    local written_pre = "__obj:at:name[a];\n__obj:at:name[a] = 1;\n__obj:at:name[__obj:at:friend[a]];"
    if not compile_and_dump("-- __obj:at:name[a] 等 --", written_pre, prefix) then os.exit(1) end

    -- ---------- 4. 自定义前缀 ----------
    print("\n========== 4. 自定义前缀 my:at: ==========")
    local custom = stope.compiler.MemberAccessConfig.new()
    custom.mode = stope.compiler.MemberAccessConfig.Mode.Prefix
    custom.prefix = "my:at:"
    compile_and_dump("", "a.name;", custom)

    print("\n说明：本 demo 只产出字节码，不启动 VM。前缀模式产出的 __obj:at:name")
    print("      是导出标识符，需宿主自行绑定；参见 demo05 / demo06 的对象模型。")
end

main()
