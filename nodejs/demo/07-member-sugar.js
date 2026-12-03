// Demo 07: `.` 取成员的两种语法糖 —— 只编译 + 反汇编，不运行。
// 对应 cpp/demo/07-member-sugar.cpp 与 gdscript/demo/demo_07.gd。
//
// 运行：node demo/07-member-sugar.js
//
// Stope 本身没有对象模型：`.` 只是编译期的名字改写（OQ-11）。同一句 `a.name`
// 按编译设置产出两种字节码，运行时怎么解释 `__obj:at:name` 这个标识符是宿主
// 的事——编译器不校验、不报错。本 demo 不接执行器，只把两种产物打出来对照。
//
//   默认（Subscript）：a.name  →  a["name"]        → At(a, "name")
//   可选（Prefix）   ：a.name  →  __obj:at:name[a] → At(__obj:at:name, a)
//
// 注意两种产物的 container / key 是**反的**：默认模式容器是 a、键是字符串；
// 前缀模式容器是导出标识符 __obj:at:name、键是 a。这正是必须让 Compiler
// （而不是 Parser）做降级的原因——Parser 产出的 MemberExpr 是中性的。
//
// 前缀由编译设置提供，默认 `__obj:at:`（含尾部冒号）；宿主可用自己的前缀。
// Node.js 侧配置入口：`new MemberAccessConfig()`，设 mode / prefix，再作为
// 第二参传给 `new Compiler(null, memberAccess)`。

import {
  Lexer,
  Parser,
  AST,
  Compiler,
  MemberAccessConfig,
  Program,
  DisasmNoCustom,
  Result,
} from '../src/index.js'

const SRC = `
a.name;
a.name = 1;
a.friend.name;
`

const WRITTEN_SUB = `a["name"];
a["name"] = 1;
a["friend"]["name"];`
const WRITTEN_PREFIX = `__obj:at:name[a];
__obj:at:name[a] = 1;
__obj:at:name[__obj:at:friend[a]];`

console.log('源码：')
console.log('    a.name;')
console.log('    a.name = 1;')
console.log('    a.friend.name;')

// 编译 + 反汇编，不运行。返回是否成功。
// 每次都新建 Compiler：配置在构造时拷进 Compiler，事后再改 memberAccess 无效。
function compileAndDump(title, src, memberAccess) {
  if (title) console.log(title)
  const lexer = new Lexer(src)
  const parser = new Parser(lexer)
  const tree = new AST.Prog()
  parser.ParseProgram(tree)
  for (const e of lexer.errors) console.log('  lexer: ' + e)
  for (const e of parser.errors) console.log('  parser: ' + e)

  const compiler = new Compiler(null, memberAccess)
  const program = new Program()
  const rc = compiler.Compile(tree, program)
  for (const e of compiler.errors) console.log('  compiler: ' + e)
  if (rc !== Result.Success || lexer.errors.length > 0 || parser.errors.length > 0) {
    return false
  }
  console.log(DisasmNoCustom(program))
  return true
}

// ---------- 1. 默认模式：降级成 ["m"] ----------
console.log('\n========== 1. 默认 Subscript：a.name → a["name"] ==========')
const subscript = new MemberAccessConfig()
if (!compileAndDump('', SRC, subscript)) process.exit(1)

// ---------- 2. 前缀模式：降级成 __obj:at:name[a] ----------
console.log('\n========== 2. Prefix：a.name → __obj:at:name[a] ==========')
const prefix = new MemberAccessConfig()
prefix.mode = MemberAccessConfig.Mode.Prefix // prefix 默认 __obj:at:
if (!compileAndDump('', SRC, prefix)) process.exit(1)

// ---------- 3. 手写等价形式：产物逐字节相同 ----------
// 前缀是编译设置提供的：换个前缀，手写形式也要跟着换。
console.log('\n========== 3. 手写形式对照（产物应与上面逐字节相同） ==========')
if (!compileAndDump('-- a["name"] 等 --', WRITTEN_SUB, subscript)) process.exit(1)
if (!compileAndDump('-- __obj:at:name[a] 等 --', WRITTEN_PREFIX, prefix)) process.exit(1)

// ---------- 4. 自定义前缀 ----------
console.log('\n========== 4. 自定义前缀 my:at: ==========')
const custom = new MemberAccessConfig()
custom.mode = MemberAccessConfig.Mode.Prefix
custom.prefix = 'my:at:'
compileAndDump('', 'a.name;', custom)

console.log('\n说明：本 demo 只产出字节码，不启动 VM。前缀模式产出的 __obj:at:name')
console.log('      是导出标识符，需宿主自行绑定；参见 demo05 / demo06 的对象模型。')
