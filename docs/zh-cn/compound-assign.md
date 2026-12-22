# 复合赋值：`+=` 等七个运算符与 `Load` 指令

> 跨实现契约。方案已定夺（2026-12-20，用户拍板**用 `Load`**，不用 `a = a op (...)` 的
> 纯展开）。**落地状态：十份实现已加复合赋值语法与 `Load` 指令（2026-12-21），
> 2026-12-22 纳入共享 golden（CA-01…10 / LEX-CA-01…09）**。
> 其中 C++ / Python / Node.js / C# / GDScript / Rust / Lua / Go 八份的 `Load` 支持
> 宿主 `Handle` 左值；**Zig / Java 的参考 VM 没有 Handle 宿主开口，其 `Load` 仅支持
> 标识符左值**（对象成员左值会报 "can only read a reference"）——这是 OQ-11 遗留的
> `HandleDeref` 落地差异在这两份上的延续，不是复合赋值新引入的问题。
> 设计取舍记在 [`open-questions.md`](open-questions.md) OQ-14。
> 本文给出语法形态、降级产物、新指令语义与同步清单。

## 1. 决定摘要

复合赋值 `a += b` 语义等价于 `a = a + b`，但**左值只求值一次**。为此新增一条 VM 指令
`Load`（栈效果 `[ref] → [ref, value]`，非破坏读取），而不是在 Parser 里把左值子树复制
两份展开。

理由：纯展开对标识符左值无害（两次查同一槽），但对宿主引用型左值（`obj.m`、`obj[key]`）
会把左值表达式求值两次——[`demo/06-gc/ObjectManager.cpp`](../../cpp/demo/06-gc/ObjectManager.cpp)
的 `At` 每次都 `Bind` 一个新成员描述符，两次求值 = 两次分配，若左值本身含调用则副作用
也翻倍。主流语言（C/Java/Python/JS）的复合赋值都只求值左值一次，Stope 对齐该语义。

## 2. 语法形态

新增七个 token，均不可有空格：前六个是双字符、`/i=` 是三字符。

| 运算符 | token | 等价展开 | 复用 opcode |
| --- | --- | --- | --- |
| `+=` | `AddAssign` | `a = a + b` | `Add` |
| `-=` | `SubAssign` | `a = a - b` | `Sub` |
| `*=` | `MulAssign` | `a = a * b` | `Mul` |
| `/=` | `DivAssign` | `a = a / b` | `Div` |
| `%=` | `ModAssign` | `a = a % b` | `Mod` |
| `/i=` | `IDivAssign` | `a = a idiv b` | `IDiv` |
| `^=` | `PowAssign` | `a = a ^ b` | `Pow` |

表格顺序与 `token.hpp` 的运算符顺序（`Add, Sub, Mul, Div, IDiv, Mod, Pow`）对齐，
也对应 `syntax-reference.md` 优先级表第 6 级 `* / idiv %`。注意这是**呈现顺序**：
TokenType 枚举值仍追加在末尾（49–55 七个新号），不按此顺序插入中间重排——
token 编号不像 opcode 那样被钉死、也不进 golden（用 token 名字），插队只会让
十份实现的存量编号平移、没有收益。

整除复合赋值用 `/i=`（`/` = 除、`i` = integer）：`idiv` 是关键字，若支持 `idiv=`
必须改 `scanIdent`——该函数第二循环会 `skipWs`，在 `NextToken` 里补判断无法区分
"紧贴"与"有空格"，只能把判断插在 `scanIdent` 第一循环之后、且限定 `parsed == "idiv"`
（否则 `foo=1` 会被吞成 `Ident("foo=")`）。`/i=` 则在 `NextToken` 的 `/` 分支加
`test(u"/i=")` 吞 3 字符即可，一处局部改动、不动 `scanIdent`、不动关键字表。
`//=` 不可用：`//` 是单行注释起始。
`a++` / `++a` 也不纳入（自增有左值/右值语义分歧，且要定语句还是表达式，是另一条设计）。

语法类别仍是**语句**，不是表达式：沿用
[`syntax-reference.md` §3.2](syntax-reference.md) 的 `expr_or_assign_stmt`，扩展为
`expr [ ("=" | "+=" | ...) expr ] ";"`。因此不能链式复合赋值，也不能嵌进表达式。

Parser 产中性 `CompoundAssignStmt{op, leftExpr, rightExpr}`（op 取七个枚举之一），
不复制左值子树；降级放 Compiler。这样降级规则集中一处，且与 OQ-11 的 `MemberExpr`
同构：Parser 只记语法事实，Compiler 决定产物。

## 3. 降级产物

```
Visit(left 作为 ref)     // IdentExpr → PushId；否则 Visit(left) 得 Handle 引用
Load                     // → [ref, old]，ref 保留在栈上
Visit(right)             // → [ref, old, rhs]
<对应 opcode>            // → [ref, old op rhs]（作用于栈顶两个，ref 在下面不动）
Assign                   // → []，AtTop(2) 取 ref 写回
```

栈演变（以 `obj.m += b` 为例）：

```
At(__obj:at:m, obj)  → [H]          左值求值一次，H 是绑定描述符
Load                 → [H, old]     HandleDeref(H, out) 读出字段值，H 保留
PushValue(b)         → [H, old, b]
Add                  → [H, old+b]   二元运算只消费栈顶两个，ref 在下面
Assign               → []           HandleAssign(H, old+b)
```

标识符左值同理，只是 `ref` 是 `PushId` 压的槽号引用，`Load` 读 `variables[idx]`：

```
PushId(a)   → [ref_a]
Load        → [ref_a, old]
PushValue(b)→ [ref_a, old, b]
Add         → [ref_a, old+b]
Assign      → []
```

与手写 `a = a + b` 的产物相比，仅多一条 `Load`、少一次左值求值；其余字节一致。
这条"仅差一条 Load"可像 OQ-11 那样写成各实现本地单测的对拍断言。

## 4. `Load` 指令语义

新增 opcode `Load`，追加在末尾取编号 **33**（`Return` 之后），总数 33 → 34。
编号必须由标准钉死且不能重排已分配的号（[vm-guide.md §5](vm-guide.md)），
所以只能追加、不能插在 `PushValue` 附近。栈效果 `[ref] → [ref, value]`：

| ref 类型 | 行为 |
| --- | --- |
| `Identifier`（`PushId` 压入） | 读 `variables[idx]` 的值压栈；ref 原样保留 |
| `Handle`（宿主引用） | 调 `HandleDeref(s, ref, out)`，把 `out` 压栈；ref 原样保留 |
| 其它 | 报 `"Load can only read a reference. "`，栈不动 |

要点：

- **非破坏**是 `Load` 与现有 `derefRValue` 的根本区别。后者先 `Clear2` 旧句柄再
  `Move` 进值，栈顶的 ref 被就地替换——这正是纯展开做不到的原因。
- `HandleDeref` 是 OQ-11 加的**第四个宿主开口**，签名 `HandleDeref(s, handle, out)`，
  `out` 是独立输出参数，天然适合非破坏读取。`Load` 直接复用它，不再加宿主开口。
- `Load` 是**通用指令**，不只服务复合赋值。将来 `a.m++`、`obj[key] += b` 等任何
  "读引用但保留引用"的场景都能复用；这次把它做成独立 opcode 而非融合进 `Assign`，
  就是为这个通用性。

## 5. 左值范围

支持两类可写引用左值：

1. **标识符** `a += b`：`PushId` 压槽号引用，`Load` 读槽值。
2. **宿主引用型左值**：`obj.m += b`、`obj[key] += b` 等，只要 `Visit(left)` 压出的是
   `Handle`（对象模型的成员绑定描述符，或宿主容器 `At` 返回的绑定描述符）。
   `Load` 走 `HandleDeref`，`Assign` 走 `HandleAssign`，语义与原手写赋值完全一致。

原生 `String` / `BinArr` 的元素是**只读**的（既有约定，见
[vm-guide.md](vm-guide.md) §5.1）：`At` 返回整数值（码元 / 字节）而非引用，
`s[i] = v` 本来就不能写，`s[i] += v` 同理。可写左值与手写赋值完全相同，复合赋值
不引入新的左值限制。

左值校验沿用现状：Parser 仍不做左值检查（OQ-4 待定夺），`1 += 2;` 语法通过，
运行期 `Load` 干净报错。

## 6. 词法与 golden

lexer 在 `+` `-` `*` `/` `%` `^` 的分支加一位前瞻：紧跟 `=` 时出复合 token，否则
按原单字符运算符处理。`=` 单独仍是 `Assign`；`==` 已是 `EQ`，不受影响。
token 数 49 → 56。`/i=` 由 `/` 分支的 `test(u"/i=")` 识别、吞 3 字符；
`/i =`（有空格）与单独的 `/i` 保持现状（分别是 `Div` + `Ident` + `Assign`、`Div` + `Ident`）。

- `golden_lex.txt` 加 6 条（每种运算符一条），并重生成断言计数。
- `golden.txt` 加复合赋值用例：SHAPE 显示中性节点 `CompAssign(op, left, right)`，
  OUT 才是降级后的 `ref + Load + rhs + Op + Assign`；新增条目不影响既有用例编号。
- 各实现本地单测加"与手写展开仅差一条 Load"的逐字节断言（Prefix 模式与
  Subscript 模式各测一遍，覆盖 §5 两类左值）。

## 7. 同步清单与前置

十份实现（cpp / gdscript / nodejs / csharp / python / rust / lua / go / zig / java）
全要改：

| 层 | 改动 |
| --- | --- |
| token / lexer | 七个新 token：六个符号分支前瞻一位、`/i=` 走 `/` 分支 `test(u"/i=")` 吞 3 字符；`scanIdent` 与关键字表不动 |
| AST / Parser | `CompoundAssignStmt` 中性节点 |
| Compiler | 降级为 `ref + Load + rhs + Op + Assign` |
| opcode / VM | 新增 `Load` 指令 + `HandleDeref` 调用分支，编号表、指令名表同步 |

**`HandleDeref` 落地情况**：OQ-11 留下"只有 C++ 有第四个开口"的差异。本次在
Python / Node.js / C# / GDScript / Rust / Lua / Go 七份上补齐了 `HandleDeref`
（默认原样返回，与 C++ 一致），这七份的 `Load` 因此支持宿主 `Handle` 左值。
Zig / Java 的参考 VM 没有 Handle 宿主开口机制，其 `Load` 只认 `Identifier`，
留待后续单独补 Handle 机制时一并处理。

文档同步：`syntax-reference.md` §2.7 / §3.2 / §4 运算符优先级表、`vm-guide.md` §5
指令表、`compiler-test-plan.md`、跨实现 quick-start，以及本契约文档。

## 8. 落地后

按发布纪律：加 opcode 与 token 属于"改变公开词法/指令表"的跨实现变更，随下一个
次版本发布（当前 0.6.0 → 0.7.0）；CHANGELOG 记录新指令、新 token 与不兼容点
（旧代码不含这些字符序列，实际不产生兼容性问题）。落地后本条转入 §4 索引，
详情留在本文件。
