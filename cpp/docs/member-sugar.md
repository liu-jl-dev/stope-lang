# `.` 取成员：两种编译期语法糖（C++ 实现笔记）

> 对应 `demo/07-member-sugar.cpp`（目标 `demo07`，只编译 + 反汇编，不跑 VM）。
> 跨实现契约见 [`docs/zh-cn/member-sugar.md`](../../docs/zh-cn/member-sugar.md)；
> 设计定夺见 [`docs/zh-cn/open-questions.md`](../../docs/zh-cn/open-questions.md) OQ-11。

## 一句话

Stope 语言本身**没有对象模型**，也没有「字段访问」语义。`.` 只是编译期的
**名字改写**：把 `a.name` 这句中性的「谁的哪个成员」，按编译设置降级成两条
已有的 `At` 指令路径之一。运行时 `__obj:at:name` 是什么、该怎么解释，全是
宿主的事——编译器不校验、不报错。

## 两种模式

编译设置是 `MemberAccessConfig`（`compiler.hpp`），作为 `Compiler` 的第二个
构造参数。默认 `Subscript`。

| mode | 前缀 | `a.name` 的产物 | 等价手写 |
| --- | --- | --- | --- |
| `Subscript`（默认） | 不用 | `At(a, "name")` | `a["name"]` |
| `Prefix` | `memberAccess.prefix`（默认 `__obj:at:`） | `At(__obj:at:name, a)` | `__obj:at:name[a]` |

两个关键点：

1. **container / key 是反的**。默认模式容器是 `a`、key 是字符串；前缀模式
   容器是导出标识符 `__obj:at:name`、key 是 `a`。这正是切换必须放在 Compiler
   的原因——Parser 只产出中性的 `MemberExpr{container, name}`，两种产物的字节
   差异由 Compiler 决定（OQ-11、OQ-2「编译期决策不动 AST」的先例）。
2. **两种模式产物逐字节一致于各自的手写形式**。默认模式与 `a["name"]` 相同，
   前缀模式与 `__obj:at:name[a]`（含给定的前缀）相同。`test_compiler.cpp` 的
   C-76…C-80 用完整 Program 序列化锁死这条契约；`demo07` 可目视核对。
   带前缀的产物**不进跨实现共享 golden**（golden 基准固定默认模式）。

前缀由编译设置提供、默认 `__obj:at:`（含尾部冒号），可改成任意字符串（如
`my:at:`）。词法支持多段冒号标识符， `__obj:at:name` 是合法标识符。宿主拿到的
是一个普通的隐式导出变量，如何绑定由宿主决定；demo05/06 的 `DocVisitor`
处理的是 `obj:<名>` 形式，`__obj:at:` 前缀需要宿主自行识别（本实现只负责产出）。

## 链式与赋值

链式 `a.b.c` 两种模式各自与嵌套的手写形式逐字节一致：

- 默认：`At(At(a, "b"), "c")` ≡ `a["b"]["c"]`
- 前缀：`At(__obj:at:c, At(__obj:at:b, a))` ≡ `__obj:at:c[__obj:at:b[a]]`

赋值左值 `a.name = 1` 同样成立——`At` 的绑定描述符作左值时走 `Assign` 的
`HandleAssign` 路径（见 `object-oriented.md`）。

> 链末尾的 rvalue 读（把 `obj:name[p]` 当值传给 `println`）由 BasicVM 的第四
> 个开口 `HandleDeref` 解决，见 `basic-vm.md` §3；那是运行期宿主机制，与本节
> 的编译期语法糖是两件事。

## 词法注意点（2026-11-30 规则收紧，十份同步）

`.` 的判定是**纯前瞻，无词法状态**：

- `.` 后紧跟**数字** → 小数（`.5`）；
- `.` 后不是数字（单独 `.`、`.e5`、`._`、标识符起始）→ `Dot` token；
- 数字开头的小数（`1.`、`1..2`、`1.5.5`）由 `isDigit` 分支处理，不受影响。

最初的实现靠「上一 token 可结表达式 + 下一字符是字母」判断，以保留
`._` / `.e5` 的 `invalid float.` 历史行为；但那需要 Lexer 多一个状态字段，
且不支持 `_` 开头的成员名。收紧规则后去掉了状态，代价是共享
`golden_lex.txt` 的三条用例反转（LEX-N-F-09/F-10A/F-10B）:

| 用例 | 旧 | 新 |
| --- | --- | --- |
| `SRC=.` | `Invalid` + `invalid float.` | `Dot` |
| `SRC=.e5` | `Invalid` + `invalid float.` | `Dot Ident(e5)` |
| `SRC=._` | `Invalid` + `invalid float.` | `Dot Ident(_)` |

十份实现的 Lexer、TokenType（追加 `Dot`）与本地测试已同步；跨实现契约见
`docs/zh-cn/lexer-test-plan.md` §2.3 / §B-6 / §LEX-N-F。

## 用法

```cpp
Compiler compiler;                       // 默认 Subscript：a.m → a["m"]
MemberAccessConfig cfg;
cfg.mode = MemberAccessConfig::Mode::Prefix;
Compiler compiler2(nullptr, cfg);        // a.m → __obj:at:m[a]
Program out;
compiler2.Compile(tree, out);
```

跑 `cmake --build build --target demo07 && ./build/demo07` 看两种产物的实际反汇编。
`demo07` 的定位是教程；完整输出已贴在[跨实现契约文档](../../docs/zh-cn/member-sugar.md)的「demo07 完整输出」一节。

## 落地范围

两种语法糖已在**十份实现**全部落地：Lexer / Parser / AST / Compiler / 本地测试；
`demo07` 是 C++ 侧的教学示例。共享 `golden.txt` 新增 F-19…F-23 五条默认模式
用例（总数 229），Prefix 模式仍由各实现本地单测守门。跨实现契约见
[`docs/zh-cn/member-sugar.md`](../../docs/zh-cn/member-sugar.md)。
