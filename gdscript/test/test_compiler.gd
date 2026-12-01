# 测试脚本不注册 class_name；依赖以 preload 常量引入。
const Ast = preload("res://addons/stope/ast.gd")
const Compiler = preload("res://addons/stope/compiler.gd")
const Debug = preload("res://addons/stope/debug.gd")
const Lexer = preload("res://addons/stope/lexer.gd")
const Opcode = preload("res://addons/stope/opcode.gd")
const Parser = preload("res://addons/stope/parser.gd")
const Program = preload("res://addons/stope/program.gd")
const Result = preload("res://addons/stope/stope_result.gd")
const TestUtil = preload("res://test/test_util.gd")

# 编译器测试。契约见 docs/zh-cn/compiler-test-plan.md。
#
# 期望值来自 C++ 侧探针 dump 的 test/data/golden.txt（229 条）的
# CMP / OUT / CERRS 三个字段，走完整 Lexer -> Parser -> Compiler，
# 比对返回码、Program 序列化串、编译器错误列表。

const GOLDEN := 'res://test/data/golden.txt'
const DISASM := 'res://test/data/golden_disasm.txt'

static func run(rep:TestUtil.Report) -> void:
	var cases := TestUtil.read_golden(GOLDEN)
	if cases.is_empty():
		rep.add_fail(str('  FAIL 编译器：读不到 ', GOLDEN))
		return
	for c in cases:
		var id:String = c.get('ID', '')
		var src := TestUtil.unesc(c.get('SRC', ''))
		var fold:bool = c.get('FOLD', '0') == '1'
		# PRE：预导出名单，逗号分隔（空元素表示一个空名字）；字段为空 = 不预导出
		var pre_field:String = c.get('PRE', '')
		var pre:Array = pre_field.split(',') if pre_field != '' else []
		var got := _one(src, fold, pre)
		for k in ['CMP', 'OUT', 'CERRS']:
			rep.check(id, k, c.get(k, ''), got[k])
	_check_dup(rep)
	_check_disasm(rep)
	_check_member_sugar(rep)

# `.` 取成员语法糖的本地断言。前缀模式是编译设置，不进共享 golden
# （golden 只覆盖默认 Subscript 的 F-19..F-23）。用 dump_program 单行串逐字节
# 比对：语法糖产物必须和手写等价形式完全相同。
static func _check_member_sugar(rep:TestUtil.Report) -> void:
	var cfg := TestUtil.custom_config()
	var sub := _member_out('a.m;', cfg)
	rep.check('M-SUB', 'F-19 OUT',
		'code[PushValue(0) PushString(0) At(1) Pop] vars=1 stack=2 maxRet=0 '
		+ 'ints=[] floats=[] strs=[m] binarrs=[] exports=[a:0]', sub)
	rep.check('M-SUB', 'a.m == a["m"]', sub, _member_out('a["m"];', cfg))
	rep.check('M-SUB', 'a.b.c == a["b"]["c"]',
		_member_out('a["b"]["c"];', cfg), _member_out('a.b.c;', cfg))
	rep.check('M-SUB', 'a.m = 1 == a["m"] = 1',
		_member_out('a["m"] = 1;', cfg), _member_out('a.m = 1;', cfg))
	rep.check('M-SUB', 'a.b:c == a["b:c"]',
		_member_out('a["b:c"];', cfg), _member_out('a.b:c;', cfg))

	var pre_cfg := Compiler.MemberAccessConfig.new()
	pre_cfg.mode = Compiler.MemberAccessConfig.Mode.Prefix
	rep.check('M-PREFIX', 'a.m == __obj:at:m[a]',
		_member_out('__obj:at:m[a];', cfg, pre_cfg), _member_out('a.m;', cfg, pre_cfg))
	rep.check('M-PREFIX', 'a.b.c == __obj:at:c[__obj:at:b[a]]',
		_member_out('__obj:at:c[__obj:at:b[a]];', cfg, pre_cfg),
		_member_out('a.b.c;', cfg, pre_cfg))
	var my_cfg := Compiler.MemberAccessConfig.new()
	my_cfg.mode = Compiler.MemberAccessConfig.Mode.Prefix
	my_cfg.prefix = 'my:at:'
	rep.check('M-PREFIX', '自定义前缀 my:at:',
		_member_out('my:at:m[a];', cfg, my_cfg), _member_out('a.m;', cfg, my_cfg))

static func _member_out(src:String, cfg, member_config = null) -> String:
	var lx := Lexer.Lexer.new(src)
	var ps := Parser.Parser.new(lx, cfg)
	ps.const_folding = false
	var ast := Ast.Prog.new()
	ps.parse_program(ast)
	var c := Compiler.Compiler.new(cfg, member_config)
	var out := TestUtil.new_program()
	c.compile(ast, out)
	return TestUtil.esc_(TestUtil.dump_program(out, cfg.opcodes))

static func _one(src:String, fold:bool, pre:Array = []) -> Dictionary:
	# 前端：Lexer + Parser
	var cfg := TestUtil.custom_config()
	var lx := Lexer.Lexer.new(src)
	var ps := Parser.Parser.new(lx, cfg)
	ps.const_folding = fold
	var ast := Ast.Prog.new()
	ps.parse_program(ast)

	# 后端：Compiler
	var c := Compiler.Compiler.new(cfg)
	var out := TestUtil.new_program()
	var rc:int = c.compile(ast, out, pre)
	return {
		'CMP': 'OK' if rc == Result.Success else 'ERR',
		'OUT': TestUtil.esc_(TestUtil.dump_program(out, cfg.opcodes)),
		'CERRS': TestUtil.join_esc(c.errors, TestUtil.esc_),
	}

# 指令表注册的查重。C++ 的 addCustomOpcode 遇到同名返回
# DuplicateWithBuiltinOpcode 且**不插入**；GDScript 侧以前是直接覆盖，
# 调用看起来成功、实际把先注册的那个悄悄换掉了。
static func _check_dup(rep:TestUtil.Report) -> void:
	var cfg := TestUtil.custom_config() # 已有 myop / vop 两个
	rep.check('C-DUP', '新名字', str(Result.Success),
		str(cfg.add_custom_opcode('dup', 200, 0)))
	rep.check('C-DUP', '重名返回值', str(Result.DuplicateWithBuiltinOpcode),
		str(cfg.add_custom_opcode('dup', 201, 5)))
	rep.check('C-DUP', '保留首次注册', '200/0',
		str(cfg.opcodes['dup'].opcode, '/', cfg.opcodes['dup'].arg_num))
	rep.check('C-DUP', '条数没变', '3', str(cfg.opcodes.size()))

# 反汇编器（Debug.disasm）与 C++ 的 DumpProgram 逐字节比对。
# 反汇编不是标准的一部分（debug.hpp 是调试工具），但两侧都实现了，输出就该一样：
# 列宽、表顺序、warning 文案这些手写期望值必错，所以数据照旧由 C++ 探针 dump。
static func _check_disasm(rep:TestUtil.Report) -> void:
	var cases := TestUtil.read_golden(DISASM)
	if cases.is_empty():
		rep.add_fail(str('  FAIL 反汇编：读不到 ', DISASM))
		return
	for c in cases:
		var id:String = c.get('ID', '')
		var prog:Program.Program
		var cfg:Opcode.CustomOpcodeConfig
		if c.get('MODE', 'src') == 'raw':
			prog = _from_ops(c.get('OPS', ''))
		else:
			cfg = _dis_cfg(c.get('CFG', 'main'))
			prog = _compile(TestUtil.unesc(c.get('SRC', '')), cfg)
		if prog == null:
			rep.add_fail(str('  FAIL ', id, '：编译失败（数据里这条是能编译的）'))
			continue
		rep.check(id, 'DIS', c.get('DIS', ''),
			TestUtil.esc_(Debug.disasm(prog, cfg)))

static func _dis_cfg(name:String) -> Opcode.CustomOpcodeConfig:
	if name == 'none': return null	# 编译与反汇编都不传 config
	var cfg := Opcode.CustomOpcodeConfig.new()
	if name == 'collide':
		# 故意用内置 Add 的编号：反汇编只能按内置解码，并报一条 warning
		cfg.add_custom_opcode('my:steal', Opcode.Opcode.Add, 2)
	else:
		cfg.add_custom_opcode('myop', 100, 2)
		cfg.add_custom_opcode('vop', 101, -1)
	return cfg

static func _compile(src:String, cfg:Opcode.CustomOpcodeConfig) -> Program.Program:
	var lx := Lexer.Lexer.new(src)
	var ps := Parser.Parser.new(lx, cfg)
	var ast := Ast.Prog.new()
	ps.parse_program(ast)
	var c := Compiler.Compiler.new(cfg)
	var out := Program.Program.new()
	if c.compile(ast, out) != Result.Success: return null
	return out

# MODE=raw 的记录：源码造不出来的 Program（未知编号、缺操作数），按 OPS 直接拼
static func _from_ops(ops:String) -> Program.Program:
	var p := Program.Program.new()
	for s in ops.split(','):
		if s == '': continue
		p.opcodes.append(int(s))
	return p
