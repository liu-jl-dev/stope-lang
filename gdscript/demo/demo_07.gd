extends Node

# 统一入口：addons/stope 不注册全局类，preload 门面后按 Stope.模块 访问
const Stope = preload("res://addons/stope/stope.gd")

# Demo 07: `.` 取成员的两种语法糖 —— 只编译 + 反汇编，不运行。
# 对应 cpp/demo/07-member-sugar.cpp。
#
# Stope 本身没有对象模型：`.` 只是编译期的名字改写（OQ-11）。同一句 `a.name`
# 按编译设置产出两种字节码，运行时怎么解释 `__obj:at:name` 这个标识符是宿主
# 的事——编译器不校验、不报错。本 demo 不接执行器，只把两种产物打出来对照。
#
#   默认（Subscript）：a.name  →  a["name"]        → At(a, "name")
#   可选（Prefix）   ：a.name  →  __obj:at:name[a] → At(__obj:at:name, a)
#
# 注意两种产物的 container / key 是**反的**：默认模式容器是 a、键是字符串；
# 前缀模式容器是导出标识符 __obj:at:name、键是 a。这正是必须让 Compiler
# （而不是 Parser）做降级的原因——Parser 产出的 MemberExpr 是中性的。
#
# 前缀由编译设置提供，默认 `__obj:at:`（含尾部冒号）；宿主可用自己的前缀。
# GDScript 侧配置入口：`Stope.Compiler.MemberAccessConfig.new()`，设 mode / prefix，
# 再作为第二参传给 `Stope.Compiler.Compiler.new(null, cfg)`。

const SRC := """
a.name;
a.name = 1;
a.friend.name;
"""

const WRITTEN_SUB := "a[\"name\"];\na[\"name\"] = 1;\na[\"friend\"][\"name\"];"
const WRITTEN_PREFIX := "__obj:at:name[a];\n__obj:at:name[a] = 1;\n__obj:at:name[__obj:at:friend[a]];"

func _ready() -> void:
	demo()
	get_tree().quit()

func demo() -> void:
	print('源码：')
	print('    a.name;')
	print('    a.name = 1;')
	print('    a.friend.name;')

	# ---------- 1. 默认模式：降级成 ["m"] ----------
	print('\n========== 1. 默认 Subscript：a.name → a["name"] ==========')
	var subscript := Stope.Compiler.MemberAccessConfig.new()
	if not compile_and_dump('', SRC, subscript):
		return

	# ---------- 2. 前缀模式：降级成 __obj:at:name[a] ----------
	print('\n========== 2. Prefix：a.name → __obj:at:name[a] ==========')
	var prefix := Stope.Compiler.MemberAccessConfig.new()
	prefix.mode = Stope.Compiler.MemberAccessConfig.Mode.Prefix  # prefix 默认 __obj:at:
	if not compile_and_dump('', SRC, prefix):
		return

	# ---------- 3. 手写等价形式：产物逐字节相同 ----------
	# 前缀是编译设置提供的：换个前缀，手写形式也要跟着换。
	print('\n========== 3. 手写形式对照（产物应与上面逐字节相同） ==========')
	if not compile_and_dump('-- a["name"] 等 --', WRITTEN_SUB, subscript):
		return
	if not compile_and_dump('-- __obj:at:name[a] 等 --', WRITTEN_PREFIX, prefix):
		return

	# ---------- 4. 自定义前缀 ----------
	print('\n========== 4. 自定义前缀 my:at: ==========')
	var custom := Stope.Compiler.MemberAccessConfig.new()
	custom.mode = Stope.Compiler.MemberAccessConfig.Mode.Prefix
	custom.prefix = 'my:at:'
	compile_and_dump('', 'a.name;', custom)

	print('\n说明：本 demo 只产出字节码，不启动 VM。前缀模式产出的 __obj:at:name')
	print('      是导出标识符，需宿主自行绑定；参见 demo05 / demo06 的对象模型。')

# 编译 + 反汇编，不运行。返回是否成功。
# 每次都新建 Compiler：配置在构造时拷进 Compiler，事后再改 cfg 对已造好的编译器无效。
static func compile_and_dump(title:String, src:String,
		cfg:Stope.Compiler.MemberAccessConfig) -> bool:
	if not title.is_empty():
		print(title)
	var lexer := Stope.Lexer.Lexer.new(src)
	var parser := Stope.Parser.Parser.new(lexer)
	var tree := Stope.Ast.Prog.new()
	parser.parse_program(tree)
	for e in lexer.errors: print('  lexer: ', e)
	for e in parser.errors: print('  parser: ', e)

	var compiler := Stope.Compiler.Compiler.new(null, cfg)
	var program := Stope.Program.Program.new()
	var rc := compiler.compile(tree, program)
	for e in compiler.errors: print('  compiler: ', e)
	if rc != Stope.Result.Success or not lexer.errors.is_empty() \
			or not parser.errors.is_empty():
		return false
	print(Stope.Debug.disasm(program))
	return true
