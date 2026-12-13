# for 循环：四种写法与迭代器降级

> 跨实现契约**草案，尚未定夺**。设计取舍记在 [`open-questions.md`](open-questions.md) OQ-13。
> 本文只讨论语言层形态与编译器降级；虚拟机不改（不加指令、不加值类型）。

## 四种候选写法

| 写法 | 语义 | 降级去向 |
| --- | --- | --- |
| `for { }` | 无限循环，等同 `while { }` | Parser 直接产 `WhileStmt(cond=null)` |
| `for expr { }` | 等同 `while expr { }` | Parser 直接产 `WhileStmt(cond=expr)` |
| `for init; cond; step { }` | C 风格三段式，三段可省 | Compiler 降级为包装块 + `WhileStmt` |
| `for ident in expr { }` | 迭代器协议，每次把当前元素绑到 `ident` | Compiler 降级为 `__iter:*` 宿主调用 + `WhileStmt` |

前两种是语法别名：Parser 层直接折叠成现有 `WhileStmt`，SHAPE 复用 `While`、
Compiler 不动；但 golden 仍要加新源码用例（源码文本不同，AST 形状相同）。
后两种才需要新语法节点和降级逻辑，本文其余部分只讨论它们。

## 词法前置：`in` 尚不是关键字

[`token.hpp`](../../cpp/include/stope/token.hpp) 与 `Lexer::keywords` 都没有 `In`；当前 `in`
是普通 `Ident`，可作变量名。要支持写法 4 必须新增 token 并同步十份 lexer、重生成
`golden_lex.txt`，代价是任何把 `in` 用作标识符的旧脚本会解析失败。

另一条路是不加关键字：Parser 在 `for` 后按 `Ident` + `Ident("in")` 前瞻，把 `in` 当上下文
关键字。这样兼容旧代码，但 `for in in x { }` 之类的边界要专门定义。两条路均未定夺。

## 写法 4 的协议（沿用 OQ-11 的前缀模式）

与 `.` 取成员同构：编译器只按编译设置拼出标识符，宿主解释其含义，语言不定义对象模型。
默认前缀建议 `__iter:`（可配置），产出五个隐式导出宿主函数：

| 标识符 | 时机 | 作用 |
| --- | --- | --- |
| `__iter:create` | 进循环前一次 | 接收 `expr` 的值，返回迭代器句柄 |
| `__iter:at_end` | 每轮开始 | 判断迭代器是否耗尽 |
| `__iter:value` | 每轮开始（`at_end` 为假时） | 取当前元素，绑定到 `ident` |
| `__iter:next` | 每轮末尾 | 推进迭代器 |
| `__iter:delete` | 整个循环退出时 | 释放迭代器 |

前缀必须由编译设置提供而非硬编码，否则将来想换协议名（像 `.` 的两种模式）没有切换点。
这五个函数的语义必须写进本文成为跨实现契约，否则十份实现的 `for-in` 会分叉；共享 golden
只比编译产物不运行，VM 用例需要宿主实际提供这五个函数。

## 三个硬伤（朴素降级的必然结果）

朴素顺序是 `create` → 循环头 `if at_end { delete; break; }` → `let n = value` → body → `next`。
它在三个出口上出错：

1. **`break` 漏 `delete`**：body 里的用户 `break` 直接跳循环尾，只有 `at_end` 那一支做了
   `delete`，迭代器泄漏。
2. **`continue` 漏 `next` → 死循环**：`onVisitContinueStmt` 跳到 `WhileScope::startIndex`
   （条件判断处），循环体末尾的 `next` 被跳过，`at_end` 永不变化。
3. **`return` 两者都漏**：body 里 `return` 绕过整轮收尾，迭代器没人回收。

根因是现有 `WhileScope` 只有 `startIndex` / `breakIndices`，没有「整环退出清理」钩子。
`defer` 也拼不出来：挂在循环体块上会每轮结算（`delete` 错），挂在外层包装块上则
`onVisitBreakStmt` 只结算 `i > wi` 的块，`break` 结算不到。
[`compiler.cpp`](../../cpp/src/compiler.cpp) 的 `onVisitWhileStmt` / `onVisitBreakStmt` /
`onVisitContinueStmt` 三处要一起改。

## 建议的控制流（待定夺）

```
<wrapper>:
  iterator = __iter:create(expr)         // 编译器内部槽，不进 idMap
loopStart:
  if __iter:at_end(iterator) goto loopEnd
  <body block>:
    n = __iter:value(iterator)           // 体块内的 let，每轮 Assign 覆盖同一槽
    ...用户语句...
  __iter:next(iterator)                  // 体块尾，continue 也汇到这里
  goto loopStart
loopEnd:
  __iter:delete(iterator)                // 正常结束 + break + return 共用
```

要点：

- **`continue` 目标指向 `next`**，不是循环头；`break` / `return` 汇合到 `delete`。
  这需要给循环作用域加一个退出清理钩子——纯编译器层改动，不加指令、不改 VM、
  不动宿主开口（与 `HandleDeref` 那种 VM 层新增无关）。
- **迭代器用内部槽**：`varAlloc.newVar()` 分配、不进 `idMap`，因此用户源码无法引用，
  也不会与用户同名变量冲突或污染 `exports`（`let` 声明的局部变量本就不进 `exports`）。
  嵌套 `for-in` 各层分配独立槽位，不互相遮蔽。
- **`n` 每轮重绑定**：体块内 `let` 编译一次分配一个槽，运行期每轮 `Assign` 覆盖。
  用户在 body 里再写 `let n` 会重复声明——是报错还是允许遮蔽，待定夺。
- **Parser 只产中性 `ForStmt{ident, expr, prog}`**，降级放 Compiler。若在 Parser 里降成
  AST，协议前缀/模式就写死了，以后无法像 `.` 那样切换。

## 写法 3 的额外问题

三段式的 `step` 与 `for-in` 的 `next` 是同一类问题：`continue` 必须执行 `step` 再回跳，
否则死循环。init 的作用域也要定（C 风格是循环内可见、循环外不可见）。若把前两种写法
和三段式一起做，包装块 + 清理钩子的机制可以复用，不必设计两套。

## 待定夺清单

1. `in` 加正式关键字，还是上下文关键字？
2. `for ; ; { }` 的 init/cond/step 三段各自的语法类别（语句还是表达式）与作用域？
3. `for-in` 的 `ident` 与 body 内同名 `let` 冲突时报错还是允许遮蔽？
4. 前缀 `__iter:` 是否做成编译设置（与 OQ-11 的 `memberAccess` 对齐）？默认取什么？
5. Clang/Python 风格的多目标解构（`for a, b in expr`）是否纳入，还是只支持单标识符？

## 同步成本

十份实现的 lexer / token / AST / Parser / Compiler 全要改；`golden_lex.txt` 与
`golden.txt` 重生成；`syntax-reference.md` §3 语法与 §3.2 语句、跨实现契约（本文）、
各实现 quick-start 都要更新。与 `.` 取成员那次（OQ-11）量级相当。
