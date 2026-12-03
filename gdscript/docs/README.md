# GDScript 实现 · 总览

`gdscript/` 是 Stope 的 **GDScript 参考实现**，以 **Godot 插件**的形式分发：一个纯库插件，
不含任何编辑器 UI。全部脚本都**不注册 `class_name` 全局类**（不占用工程的全局类命名空间、
不会与其他插件撞名），用一行 `preload` 从统一入口 `stope.gd` 引入即可。

它和 C++ 实现的关系只有一句话：**C++ 是权威实现，本实现按它逐项对齐**。两侧出现分歧，
以 `cpp/include/stope/*.hpp` 的实测行为为准，差异登记在
[`docs/zh-cn/*-test-plan.md`](../../docs/zh-cn/) 的 §7 里。

当前状态（2026-10-30）：词法 / 语法 / 编译器 / STML / 执行器五组共 **3237 条断言全绿**，
期望值全部由 C++ 侧探针 dump，不是手写的 —— 但那些数据**已经入库**，所以跑测试只需要
Godot，不需要 C++ 工具链。

> **本文是给"想用这个插件"的人看的**：§1 有什么、§2 没什么、§4 怎么装、§5 怎么用、§7 还
> 有哪些文档。要**改** `addons/stope/` 的实现，另看 §6 改动顺序 +
> [`gdscript-notes.md`](gdscript-notes.md)（语言坑与代码约定）+
> [`testing.md`](testing.md)（测试与 golden 数据怎么重生成）。

---

## 1. 包含什么

统一入口 `stope.gd` 把各组件暴露为常量（`const Stope = preload(...)` 后按 `Stope.*` 访问）：

| 组件（`Stope.*`） | 文件 | 对应 C++ |
| --- | --- | --- |
| `Stope.Opcode` | `opcode.gd` | `cpp/include/stope/opcode.hpp` |
| `Stope.Lexer` | `lexer.gd` | `cpp/include/stope/lexer.hpp` |
| `Stope.Parser` | `parser.gd` | `cpp/include/stope/parser.hpp` |
| `Stope.Ast` | `ast.gd` | `cpp/include/stope/ast.hpp` |
| `Stope.ASTVisitor` | `ast_visitor.gd` | `cpp/include/stope/ast_visitor.hpp` |
| `Stope.BinArrParser` | `binarr_parser.gd` | `cpp/include/stope/parse_binarr.hpp` |
| `Stope.ExprOptim` | `expr_optim.gd` | `cpp/include/stope/expr_optim.hpp` |
| `Stope.Compiler` | `compiler.gd` | `cpp/include/stope/compiler.hpp` |
| `Stope.Program` | `program.gd` | `cpp/include/stope/program.hpp` |
| `Stope.BasicVM` | `basic_vm.gd` | `cpp/include/stope/basic_vm.hpp` |
| `Stope.STML` | `stml.gd` | `cpp/include/stope/stml.hpp` |
| `Stope.STMLLexer` | `stml_lexer.gd` | `cpp/include/stope/stml_lexer.hpp` |
| `Stope.STMLParser` | `stml_parser.gd` | `cpp/include/stope/stml_parser.hpp` |
| `Stope.Result` | `stope_result.gd` | `cpp/include/stope/common.hpp` 的 `Result` |
| `Stope.Debug` | `debug.gd` | `cpp/include/stope/debug.hpp` |

链路是：源码 →（`Lexer`）Token →（`Parser`）AST →（`Compiler`）`Program` →
（`BasicVM.State`）结果。`Stope.ASTVisitor` 是编译器的遍历骨架；`Stope.ExprOptim` 由
`Parser` 在构造一元 / 二元节点时直接调用。

## 2. 不包含什么

- **虚拟机不是标准；内置的是一台「基础虚拟机」。** `Stope.BasicVM.State` / `Api` 会一直维护
  （修 bug、与 C++ / Node.js / C# / Python 对齐）、接口不会随意调整 —— 但指令语义、栈布局、
  宿主函数约定都不属于规范，换个执行器完全可以。能力边界：**不支持自定义指令**
  （`Api.op_map` 默认只有 33 格，
  跑 ≥ 33 的编号会 `Out of bounds get index`，要执行得自己扩表，见
  [`custom-opcode.md`](custom-opcode.md) §6）、**不支持自定义数据类型**（值只有
  `null` / 整数 / 浮点 / 字符串 / 二进制数组 / `Callable`，布尔用整数表示，没有对象或类）。
  自写执行器见 [`docs/zh-cn/vm-guide.md`](../../docs/zh-cn/vm-guide.md)。
- **STML 的两条残留差异**：属性遍历顺序是插入序（C++ 是字典序）、非 BMP 字符按码点推进
  （C++ 按 UTF-16 码元）。逐条列在
  [`docs/zh-cn/stml-test-plan.md`](../../docs/zh-cn/stml-test-plan.md) §7 的 GD-S-17/18；
  2026-10-28 之前那 14 条差异（含两条会挂死的）已全部修掉。
- **没有类型检查、没有优化 pass（常量折叠除外）、没有调试器。**

## 3. 目录

```
gdscript/
  addons/stope/          插件本体（17 个脚本 + plugin.cfg）
    stope.gd             统一入口：preload 后按 Stope.* 访问全部组件
    opcode.gd            指令集 33 条 + 自定义指令登记
    lexer.gd             Token 47 种 + 词法分析
    parser.gd            Pratt 解析器
    ast.gd               28 种节点 + shape 序列化
    ast_visitor.gd       visit_map 表驱动遍历骨架
    binarr_parser.gd     '...' 内容的字节解析
    expr_optim.gd        常量折叠
    compiler.gd          AST → Program
    program.gd           Program 数据结构（to_map / to_json_string）
    stope_result.gd      跨模块返回码（对齐 C++ 的 Stope::Result）
    debug.gd             反汇编（对齐 C++ debug.hpp 的 Disasm）
    basic_vm.gd          参考执行器（非标准）
    stml*.gd             STML 三件套（四态词法 + 宿主回调决定内容怎么切）
    plugin.cfg / .gd     插件入口，只做完整性自检
  demo/                  与 cpp/demo/ 一一对应，都要配 .tscn 才能跑
    demo_01.gd/.tscn     编译 + 运行（对齐 cpp/demo/01-quick-start.cpp）
    demo_02.gd/.tscn     解析 STML（对齐 cpp/demo/02-stml.cpp）
    demo_03.gd/.tscn     自定义指令：登记 → 编译 → 反汇编（对齐 03-custom-opcode.cpp）
    demo_04.gd/.tscn     预导出：宿主先塞形参，再编译函数体（对齐 04-pre-export.cpp）
    demo_05.gd/.tscn     宿主侧面向对象：Handle 缝 + 手动生命周期（对齐 05-object/）
      05-object/         demo_05 的多文件拆分（objects / classes / object_manager /
                         demo_api / runtime / doc_visitor，同构 cpp/demo/05-object/）
    demo_06.gd/.tscn     宿主侧垃圾回收：引用计数级联 + 标记清除（对齐 06-gc/）
      06-gc/             demo_06 的多文件拆分（objects / gc / classes / object_manager /
                         runtime / doc_visitor / demo_api，同构 cpp/demo/06-gc/）
    demo_07.gd/.tscn     `.` 取成员两种语法糖：只编译 + 反汇编（对齐 07-member-sugar.cpp）
  test/                  run_tests.gd + 五组测试 + golden 数据（数据由 cpp/tools/ 生成）
  docs/                  本目录
  project.godot          Godot 工程文件（已启用本插件）
```

## 4. 安装为一个插件

1. 把整个 `addons/stope/` 目录拷进目标项目的 `addons/` 下（目录名保持 `stope`）。
2. 在 **项目 → 项目设置 → 插件** 里启用 **Stope**；或直接在 `project.godot` 里写：

   ```ini
   [editor_plugins]

   enabled=PackedStringArray("res://addons/stope/plugin.cfg")
   ```

3. 之后在任何脚本里用一行 `preload` 引入统一入口，按 `Stope.*` 访问各组件：

   ```gdscript
   const Stope = preload("res://addons/stope/stope.gd")
   ```

   引用**内层类**要写全名：`Stope.Lexer.Lexer`、`Stope.Compiler.Compiler`、
   `Stope.STML.Element`。

插件在 `_enter_tree()` 里只做一件事：核对 17 个脚本文件是否都在，缺了就
`push_warning` 说明目录被裁剪。**它不往编辑器里加任何节点、菜单或 autoload。**

两条硬约束：

- **不要给 `addons/stope/` 下的脚本改名、移动，也不要加回 `class_name`。** 脚本之间全靠
  `preload("res://addons/stope/...")` 路径互相引用，改路径就全链路失效；注册全局类则会
  重新污染工程的全局命名空间（本实现特意零全局类，与业务代码零撞名）。
- 不注册全局类也就不依赖 `.godot/global_script_class_cache.cfg`：删掉 `.godot/`
  或换机拷贝后，无需 `--import` 刷新缓存即可直接跑。

依赖：只用 Godot 内置能力（`RegEx`、`FileAccess`、`PackedByteArray`），零第三方插件。
`basic_vm.gd` 用到了 `@abstract`，低版本 Godot 未验证；开发与实测版本是 **4.7.2**。

## 5. 五分钟上手

```gdscript
extends Node

const Stope = preload("res://addons/stope/stope.gd")

class MyArgs extends "res://addons/stope/basic_vm.gd".Arguments:
	func at(_key): return null
	func num() -> int: return 0

func _ready() -> void:
	var src := "let a = 1; let b = 2; return a + b;"

	# 1. 源码 -> AST
	var lexer := Stope.Lexer.Lexer.new(src)
	var parser := Stope.Parser.Parser.new(lexer)		# 第二参是 CustomOpcodeConfig，可省
	var tree := Stope.Ast.Prog.new()
	parser.parse_program(tree)
	if not lexer.errors.is_empty() or not parser.errors.is_empty():
		push_error(str(lexer.errors) + str(parser.errors))
		return

	# 2. AST -> Program
	var compiler := Stope.Compiler.Compiler.new()
	var program := Stope.Program.Program.new()
	if compiler.compile(tree, program) != Stope.Result.Success:
		push_error(str(compiler.errors))
		return
	print(Stope.Debug.disasm(program))

	# 3. 装配参考执行器并运行（这一段不是标准，可以整个换掉）
	var state := Stope.BasicVM.State.new()
	state.set_api(Stope.BasicVM.Api.new())
	state.set_program(program)
	state.set_arguments(MyArgs.new())
	if state.run() != Stope.Result.Success:
		push_error(str(state.errors))
		return
	print(state.returns)	# [3]
```

完整示例（含宿主函数注册、`args` / `argc` 注入）见 `demo/demo_01.gd`：

```bash
godot --headless --path gdscript res://demo/demo_01.tscn
```

预期输出 `[Host] 结果为: 15` 与 `result: 15`，与 `cpp/demo/01-quick-start.cpp` 一致。

其余 demo 与 C++ 侧同名同序：

| demo | 跑法 | 对齐 |
| --- | --- | --- |
| `demo_02.gd` | `... res://demo/demo_02.tscn` | `cpp/demo/02-stml.cpp`（只解析，不执行） |
| `demo_03.gd` | `... res://demo/demo_03.tscn` | `cpp/demo/03-custom-opcode.cpp`（只编译 + 反汇编） |
| `demo_04.gd` | `... res://demo/demo_04.tscn` | `cpp/demo/04-pre-export.cpp`（预导出 + 执行） |
| `demo_05.gd` | `... res://demo/demo_05.tscn` | `cpp/demo/05-object/`（宿主侧面向对象 + 手动生命周期） |
| `demo_06.gd` | `... res://demo/demo_06.tscn` | `cpp/demo/06-gc/`（宿主侧垃圾回收 + 标记清除） |
| `demo_07.gd` | `... res://demo/demo_07.tscn` | `cpp/demo/07-member-sugar.cpp`（两种取成员语法糖，只编译 + 反汇编） |

> `demo_02` 的宿主回调（`config` → Nevext、带 `stope` 属性 → Stope、其余 → Xml）与
> `cpp/demo/02-stml.cpp` 的 lambda 逐条对应，输入文档也是同一份。

上面这段骨架只是「够跑通」。**逐段讲解版**（每一步为什么这么写、四个 demo 的完整输出、
GDScript 侧专属的坑表）在 [`quick-start.md`](quick-start.md)。

## 6. 改动顺序

语义是 C++ 定的，所以**不要先改 GDScript**：

1. 改 `cpp/include/stope/*.hpp`（必要时同步 cpp 测试）；
2. 重跑 `cpp/tools/golden*.cpp` 刷新 `test/data/*.txt`（一条命令：`gen-golden` target）；
3. 改 `addons/stope/*.gd`；
4. `godot --headless --path gdscript --script res://test/run_tests.gd` 应当回到全绿；
5. 有必要时在 `docs/zh-cn/*-test-plan.md` §7 登记差异或划掉已修项。

反过来做（先改 GD 再改 C++）会让 golden 数据和实现互相打架，最后谁也说不清谁对。

## 7. 文档

| 想看 | 去哪 |
| --- | --- |
| **想嵌入到自己的项目**：四步 + 最小骨架 + 常见错误 | [quick-start.md](quick-start.md) |
| 每个 API 怎么调、参数与返回 | [usage.md](usage.md) |
| **解析 STML 文档**：回调 → 解析 → 读树 + 最小骨架 | [stml.md](stml.md) |
| **给编译器加自定义指令**：登记 → 编译 → 反汇编 → 执行 | [custom-opcode.md](custom-opcode.md) |
| **编译前先导出宿主变量**（形参先进作用域） | [../../docs/zh-cn/pre-export.md](../../docs/zh-cn/pre-export.md) |
| **宿主侧面向对象**：Handle 缝 + 手动生命周期 + 引用计数与 GC 的差异 | [object-oriented.md](object-oriented.md)（配 demo_05；C++ 版是教程正典） |
| **宿主侧垃圾回收**：引用计数级联 + 标记清除破环，安全点根扫描 | [gc.md](gc.md)（配 demo_06；C++ 版是语义权威） |
| **报错了**该改哪（按阶段查文案） | [troubleshooting.md](troubleshooting.md) |
| 测试怎么跑、数据怎么重生成 | [testing.md](testing.md) |
| GDScript 本身的坑与实现约定 | [gdscript-notes.md](gdscript-notes.md) |
| Stope 语法（跨实现） | [../../docs/zh-cn/syntax-reference.md](../../docs/zh-cn/syntax-reference.md) |
| 词法 / 语法 / 编译器 / STML 行为契约 | [../../docs/zh-cn/](../../docs/zh-cn/) 下的四份 `*-test-plan.md` |
| 执行器（内置基础 VM，不是标准） | [../../docs/zh-cn/vm-guide.md](../../docs/zh-cn/vm-guide.md) |
| 指令集与 `Program` 格式 | [../../docs/zh-cn/compiler-test-plan.md](../../docs/zh-cn/compiler-test-plan.md) §2 |
| 自己写执行器 | [../../docs/zh-cn/vm-guide.md](../../docs/zh-cn/vm-guide.md) |
| C++ 侧用法 | [../../cpp/docs/quick-start.md](../../cpp/docs/quick-start.md) |

### 7.1 与 C++ 侧文档的对照

两侧**语义以 C++ 为准**，但文档分工不同：本实现有两篇**语言版教程**
（[`stml.md`](stml.md) / [`custom-opcode.md`](custom-opcode.md)），用 GDScript 代码把上手动线
重写了一遍；`usage.md` 只放 API 表。与语言无关的细节（比如 STML 那 12 条语法坑）**不重复**，
直接指回 C++。

| 主题 | C++ | 本实现 |
| --- | --- | --- |
| 总览 / 入口 | [`cpp/docs/README.md`](../../cpp/docs/README.md) | 本文 |
| 四步上手 + 可复制骨架 | [`quick-start.md`](../../cpp/docs/quick-start.md) | [`quick-start.md`](quick-start.md)（逐段讲 `demo_01.gd`） |
| 常见错误 / 排错 | `quick-start.md` §8、`stml.md` §8、`custom-opcode.md` §8 | [`troubleshooting.md`](troubleshooting.md)（三张表合成一份）+ 两篇语言版各自的排错表 |
| STML 上手 | [`stml.md`](../../cpp/docs/stml.md) | [`stml.md`](stml.md)（语言版，含可跑骨架） |
| STML 语法细节 12 条 | `stml.md` §6 | **不重复**；语言版 §6 只写 GD 侧的两条差异（GD-S-17/18） |
| 自定义指令：登记 → 编译 → 反汇编 | [`custom-opcode.md`](../../cpp/docs/custom-opcode.md) | [`custom-opcode.md`](custom-opcode.md) §2–§5 |
| 自定义指令：怎么真的执行 | `custom-opcode.md` §6 | 语言版 §6（含可跑的 `op_map` 扩表代码） |
| 预导出：编译前先占好槽位 | [`docs/zh-cn/pre-export.md`](../../docs/zh-cn/pre-export.md) | **不重复**：两侧无语言差异，共用一份（签名见其 §7） |
| 执行器（栈、宿主接口、返回值） | [`basic-vm.md`](../../cpp/docs/basic-vm.md) | [`usage.md`](usage.md) §9 |
| `Value` / 引用计数 / 生命周期 | `basic-vm.md` §2、§7 | **不适用**：本实现用 `Variant` + 引擎 GC |
| 常量折叠规则总表 | [`expr-optim.md`](../../cpp/docs/expr-optim.md) | [`usage.md`](usage.md) §8 只写调用方式，语义只维护 C++ 那一份 |
| 构建 / 坑 / 行尾 | [`development.md`](../../cpp/docs/development.md) §1–§5 | [`testing.md`](testing.md) §1 + [`gdscript-notes.md`](gdscript-notes.md) §3 |
| 代码风格 | `development.md` §5 | [`gdscript-notes.md`](gdscript-notes.md) §2.6 |
| 文档协作与命名 | `development.md` §6 | [`gdscript-notes.md`](gdscript-notes.md) §2.9 |
| 四份 `*-test-plan.md`（实现笔记 + 缺陷流水） | [`cpp/docs/`](../../cpp/docs/) | [`testing.md`](testing.md) 一份覆盖五组；跨实现契约在 `docs/zh-cn/` |

> **本目录文件名一律 ASCII kebab-case**（`quick-start.md` / `gdscript-notes.md` / `testing.md` /
> `usage.md` / `troubleshooting.md`），与 `cpp/docs/development.md` §6.3 是同一条规则。
> `cpp/docs/` 与 `nodejs/docs/` 已在 2026-10-30 一并统一，全仓库没有下划线文件名了。
