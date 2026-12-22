# for 循环：四种写法与迭代器降级

> 跨实现契约。状态：**已落地（2026-12-22 用户拍板并十份同步实现）**，
> 索引见 [`open-questions.md`](open-questions.md) §4 OQ-13。
> 设计取舍与定夺理由见 `open-questions.md` OQ-13。本文只讨论语言层形态与编译器降级；
> **虚拟机不改**（不加指令、不加值类型、不动宿主开口）。

## 1. 四种写法

| 写法 | 语义 | 降级去向 |
| --- | --- | --- |
| `for { }` | 无限循环，等同 `while { }` | Parser 直接产 `WhileStmt(cond=null)`，SHAPE 为 `While(null){}` |
| `for expr { }` | 等同 `while expr { }` | Parser 直接产 `WhileStmt(cond=expr)`，SHAPE 复用 `While` |
| `for init; cond; step { }` | C 风格三段式，三段可省 | Compiler 降级为包装块 + `WhileStmt` |
| `for ident in expr { }` | 迭代器协议，每轮把当前元素绑到 `ident` | Compiler 降级为 `__iter:*` 宿主调用 + `WhileStmt` |

前两种是纯语法别名：Compiler、`Program` 字节与 `while` 完全相同；共享 golden 仍加新源码用例
（源码文本不同，AST 形状相同）。后两种产中性 `ForStmt`，降级放 Compiler。

`for` 与 `in` 都是新增的**正式关键字**（追加在 token 表末尾，不重排存量编号；当前 56 → 58）。
旧脚本若把 `for` / `in` 当标识符会解析失败，属 0.x 次版本兼容承诺内的不兼容变更。

EBNF（接在 syntax-reference §3.2）：

```ebnf
for_stmt       = "for" ( [ for_init ] ";" [ expr ] ";" [ expr ]
                       | ident "in" expr
                       | [ expr ] ) "{" program "}" ;
for_init       = "let" ident [ "=" expr ] | expr ;
```

`for_init` 允许 `let` 声明或普通表达式（赋值 / 调用 / 复合赋值均可），但**内部不带分号**；
末尾分号由 `for_stmt` 统一吃掉。解析歧义按此顺序判定：

1. `for` 后是 `Ident` 且下一 token 是 `In` → 写法 4；
2. `for` 后是 `Semi`，或读到 `Semi` 时已解析出一个表达式 → 写法 3；
3. 否则读到 `{` 前的内容是可选表达式 → 写法 2 / 写法 1。

## 2. 三段式语义

- `init` 可省；`cond` 可省，**省则视为 true**（不做字面量折叠，恒发条件判断）；
  `step` 可省，省则没有推进动作。
- `init` 声明的变量作用域是**包装块**：`cond`、`step`、body 内可见，循环结束后不可见。
- `continue` 必须先执行 `step` 再回条件判断；否则死循环。
- `break` 跳到循环退出点；`return` 从作用域结算链退出。
- `cond` 的真假按 [syntax-reference §4.5](syntax-reference.md) 真值表判定；字面量条件不折叠
  （三段式没有 `while` 的折叠先例，保持唯一套机制）。

降级骨架：

```
<wrapper block>:
  init                       // 可省
loopStart:
  cond ? goto loopEnd        // cond 可省，省略则恒真
  <body block>
step:                        // continue 汇到这里；step 可省
  step 表达式
  goto loopStart
loopEnd:
  ...循环退出清理...
```

## 3. for-in 协议（沿用 OQ-11 前缀模式）

编译器只按编译设置拼出标识符，宿主解释其含义，语言不定义对象模型。默认前缀 `__iter:`，
五个隐式导出宿主函数：

| 标识符 | 时机 | 作用 |
| --- | --- | --- |
| `__iter:create` | 进循环前一次 | 接收 `expr` 的值，返回迭代器句柄 |
| `__iter:at_end` | 每轮开始 | 判断迭代器是否耗尽 |
| `__iter:value` | 每轮开始（`at_end` 为假时） | 取当前元素，绑定到 `ident` |
| `__iter:next` | 每轮末尾 | 推进迭代器 |
| `__iter:delete` | 整个循环退出时 | 释放迭代器 |

注：`If` 指令的语义是「条件为假才跳」，`at_end` 为真表示耗尽，所以降级时在
`at_end` 之后先取 `Not` 再 `If` 到 `loopEnd`。宿主只需按表返回真值，不必取反。

前缀必须是编译设置而非硬编码，与 `memberAccess` 对齐：新增 `IteratorConfig{ prefix = u"__iter:" }`
与 `SetIteratorConfig`（各语言大小写惯例不同），五个函数由前缀 + 固定后段拼成。它们按
**隐式导出**处理：参与 `Program.exports`，宿主要提供实现；语义由宿主负责，编译器不校验。

- 迭代器用 `varAlloc.newVar()` 分配的**内部槽**，不进 `idMap`，用户源码无法引用；嵌套
  `for-in` 各层独立槽位，不互相遮蔽。
- `ident` 是 body 块内每轮重新绑定的局部槽：编译期只 `Assign` 一次，运行期每轮覆盖。
  body **顶层**再写同名 `let` 报重复声明；嵌套块遮蔽照旧允许。
- 本次只支持单标识符，不做 `for a, b in expr` 多目标解构。

降级骨架：

```
<wrapper block>:
  iterator = __iter:create(expr)      // 内部槽
loopStart:
  if __iter:at_end(iterator) goto loopEnd
  <body block>:
    ident = __iter:value(iterator)
    ...用户语句...
next:                                 // continue 汇到这里
  __iter:next(iterator)
  goto loopStart
loopEnd:
  __iter:delete(iterator)             // 正常结束 + break 共用
```

## 4. `break` / `continue` / `return` 的清理

朴素降级有三个硬伤：`break` 漏 `delete`（迭代器泄漏）、`continue` 跳循环头漏 `next`（死循环）、
`return` 两者都漏。根因是原 `WhileScope` 只有 `startIndex` / `breakIndices`，没有「整环退出清理」。

给 `WhileScope` 加两个编译期字段：

- `continueTarget`：默认 `startIndex`；三段式 / `for-in` 改为 `step` / `next` 的入口下标。
- `exitCleanup`：一段可拼接到出口的清理代码（`for-in` 为 `__iter:delete`；普通 `while`
  与无清理的三段式为空）。

出口处理：

- **正常结束**：落到 `loopEnd`，执行 `exitCleanup` 后出环。
- **`break`**：跳到 `loopEnd`（`breakIndices` 回填处），因此自然执行 `exitCleanup`；跳转前仍按
  现有规则结算越过的块 `defer`。
- **`continue`**：跳 `continueTarget`，不触发 `exitCleanup`；跳转前结算块 `defer`。
- **`return`**：走现有「结算 → PushValue → Return」链，在 `WhileScope` 这一层补发 `exitCleanup`。
  作用域由内向外结算，因此次序为：**体块 defer → 迭代器 delete → 外层 defer → 求值 → Return**。

这是纯编译器层改动：不加指令、不改 VM、不动 `HandleDeref` 之类的宿主开口。

## 5. AST 与 SHAPE

Parser 只产中性节点，`for { }` / `for expr { }` 直接产 `WhileStmt`；其余产一个 `ForStmt`
（`kind = Classic | In`，字段 `init / cond / step / ident / expr / prog`）。SHAPE：

- 三段式：`For(init; cond; step){body}`，省略位写 `null`；
- for-in：`ForIn(ident, expr){body}`。

OUT 才是降级后的指令序列。`CompoundAssignStmt` 的规则同样适用：SHAPE 不暴露协议前缀，
Prefix 模式只在 Compiler 切换。

## 6. 同步成本与测试

十份实现的 lexer / token / AST / ASTVisitor / Parser / Compiler / Scope / 测试侧 SHAPE 都要改；
`golden_lex.txt` 与 `golden.txt` 重生成。**没有新 opcode**，`kFirstCustomOpcode` 保持 34
（与 OQ-14 不同）；但 token 名表、`Shape` 函数、Parser 错误文案要同步。

- 共享 golden：探针加 `LEX-FR-01..` 词法用例、`FR-01..` 语法产物用例，十份共读。
- 各实现本地守门：Prefix 模式的 for-in、三段式 `continue` 执行 `step`、
  `break` / `continue` / `return` 三种出口的迭代器清理、与 `defer` 的结算次序。
- VM 用例需宿主实际提供五个 `__iter:*` 函数；golden 只比编译产物，不运行。
