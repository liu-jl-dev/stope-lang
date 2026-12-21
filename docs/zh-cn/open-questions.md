# 待定夺与决定记录（Open Questions）

> 收**跨实现的语言 / 编译器层 / 文档设计**问题：还没定夺的设计取舍、已定夺但未落地的改动、
> 以及已落地决定的索引。单实现内部的小事（缺陷修法、重构）仍留在各自文档
> （如 [syntax-impl.md §10](syntax-impl.md) 的 PD-x 清单），这里不重复。
>
> 状态：**待定夺** → **已定夺未落地** → **已落地**（落地后条目转入对应
> 主题文档，本表只留索引行）；被否决的问题进 **已否决**，问题就此关闭。
> 每条定夺记日期与一句话理由；定夺被推翻时不删历史，改状态并追加新决定
> （defer 出口次序两度反转即此例）。

## 1. 待定夺

| 编号 | 问题 | 背景与候选 | 倾向 |
| --- | --- | --- | --- |
| OQ-3 | **`-2 ^ 2` 的一元负号优先级**（PD-18） | 现状 `(-2)^2`（一元高于 `^`）；Python 是 `-(2^2)`，Excel 是 `(-2)^2` | 参考实现与本实现一致，倾向记录为现状 |
| OQ-4 | **parser 不校验赋值左值**（PD-10，`1 = 2;` 0 errors） | 交给语义分析，或 parser 报错 | 待定 |
| OQ-5 | **跨类型 `==` / `null` 比较是否折叠**（[expr-optim.md §10](../../cpp/docs/expr-optim.md)） | 需先定夺类型强制规则：`true == 1`、`null == 0`、`null` 参与比较的语义 | 折叠必须与运行期一致，规则未定前不动 |
| OQ-10 | **Object 与 Descriptor 是否并入同一引用计数对象池**（demo5 内存管理） | 现状 demo5：对象 `new` 堆分配（裸指针 Handle）、描述符走 `RefCountedPool`（下标 Handle），双编码并存——错种 Handle 越界崩而非干净报错；`obj:delete` 手动驱逐描述符 + 删对象，存悬垂对象指针 / 过时描述符索引风险。候选：统一进一个 `RefCountedPool`，Handle 均为池下标，`classId` 区分对象（≥0）与描述符（<0），错种经 `classId` 校验转为干净 `s.Error`；配套需把 `Type::Handle` 从"无引用计数、宿主自管"改为"VM 在 `Copy`/`Move`/`Clear2` 对其 RefInc/RefDec"（BasicVM 核心行为变化，C++ 独有），`obj:delete` 语义变 RefDec 而非立即释放，`live` 表 + `maxObjects` 上限需重想，每次值拷贝多一次引用计数增减 | 与 demo6 GC 路线重叠度高，合并考虑；demo5 暂保持双编码现状 |
| OQ-13 | **增加 `for` 循环语句：四种写法 + 迭代器降级** | 候选：① `for { }` 与 `while { }` 同；② `for expr { }` 与 `while expr { }` 同；③ `for init; cond; step { }` C 风格三段式；④ `for ident in expr { }` 迭代器协议。前两种 Parser 层折叠成现有 `WhileStmt`，SHAPE 复用 `While`、Compiler 不动（golden 仍加新用例）；后两种需新 AST 节点 + Compiler 降级。写法 4 沿用 OQ-11 前缀模式：编译器按设置拼 `__iter:*` 五个宿主函数（create / at_end / value / next / delete），宿主解释、语言不定义对象模型。**朴素降级有三个硬伤**：body 里 `break` 漏 `delete`（迭代器泄漏）、`continue` 跳循环头漏 `next`（死循环）、`return` 两者都漏；现有 `WhileScope` 无整环退出清理钩子，`defer` 挂体块每轮结算、挂外层块 `break` 结算不到，需给循环作用域加退出清理点（纯编译器层改动，不加指令、不改 VM、不动宿主开口）。前置：`in` 尚非关键字（十份 lexer + golden_lex 同步，旧代码兼容问题）；三段式 `step` 有同一 `continue` 问题；迭代器须用内部槽不进 `idMap` | 待定夺；五项待定（见详情）；倾向先定 `in` 关键字与三段式语义，再决定降级细节。详情 [`for-loop.md`](for-loop.md) |

## 2. 已定夺未落地

| 编号 | 决定（日期） | 详情 |
| --- | --- | --- |
| OQ-14 | **复合赋值 `+=` 等七运算符，用新指令 `Load` 实现左值一次求值**（2026-12-20 用户拍板）：`a += b` 等价 `a = a + b` 但左值只求值一次。否决纯展开方案（对宿主引用型左值会 `At` 两次、两次 `Bind` 分配）。Parser 产中性 `CompoundAssignStmt`，Compiler 降级为 `ref + Load + rhs + Op + Assign`；新增 opcode `Load`（编号 33、总数 34，栈效果 `[ref] → [ref, value]`、非破坏、复用 OQ-11 的 `HandleDeref` 开口）。七个 token（49→56）：六个符号 + 整除 `/i=`（`idiv` 是关键字，若做 `idiv=` 须改 `scanIdent` 且受 `skipWs` 干扰；`/i=` 只在 `/` 分支 `test(u"/i=")` 吞 3 字符，不动共用函数）；`//=` 与注释冲突不可用。左值限标识符与宿主 `Handle`（原生 String/BinArr 元素不支持，同现状）；不做 `a++`。**前置**：九份实现补齐 `HandleDeref`（目前仅 C++ 有），顺带抹平 OQ-11 落地差异。**落地进度：十份已加语法与 Load 指令（2026-12-21），各份测试全绿；跨实现 golden 未加用例。C++/Py/Node/C#/GD/Rust/Lua/Go 八份的 Load 支持宿主 Handle 左值，Zig/Java 参考 VM 无 Handle 开口、Load 仅支持标识符左值**。随下次版本发布 | [compound-assign.md](compound-assign.md) |

## 3. 已否决

| 编号 | 问题 | 否决理由（日期） |
| --- | --- | --- |
| OQ-9 | **局部常量省略 Assign（let 常量的常量传播）** | **否决（2026-11-08，用户拍板）**。`Assign` 常量还有另一层含义：**将常量从常量表加载到 State 的局部槽**——槽位必须真正持有该值，后续 `PushValue` 读槽位才有意义。省略 Assign 意味着槽位从未持有值，uniform 槽位模型（槽位 = 值的唯一事实来源）被打破；此前为 sound 推演的两态机 + while 入口 flush + if 链尾同步块等复杂机制，全部是在为打破这一层含义买单。性能上同样不占优：`PushValue(槽)` 与 `PushInt(池)` 同为一次下标读 + 入栈（basic_vm.hpp 的 opPushValue / opPushInt），整数常量路径甚至更省（跳过 `Value::Copy` 的类型分派），物化进槽位是纯语义动作而非缓存优化。问题就此关闭 |
| OQ-12 | **编译期类型追踪用于 `.` 取成员** | **绕开（2026-11-30，用户拍板）**。前缀描述符方案（OQ-11）让描述符携带全局 member id、类内排布运行期按对象 classId 查表，编译器只拼前缀 + 名字，无需类型追踪；完整 schema 参数、显式类型标注、数据流追踪三条候选均不需要。类型追踪对常量传播的独立价值另议，不挂在本问题下 |

## 4. 已落地（索引）

| 决定（日期） | 详情在哪 |
| --- | --- |
| **OQ-11 `.` 取成员两种语法糖**（2026-11-30 定夺 / 2026-12-01 十份落地）：默认 `a.m` → `a["m"]` 入标准，可选 `a.m` → `__obj:at:m[a]` 为编译选项（前缀由编译设置提供、默认 `__obj:at:`、与对象模型无关）；Parser 产中性 `MemberExpr`、Compiler 切换；共享 golden 新增 F-19…F-23（229 条），Prefix 模式各实现本地守门；链尾 rvalue 读仅 C++ 有 `HandleDeref` | [member-sugar.md](member-sugar.md) |
| **OQ-2 字面量条件折叠**（2026-11-09，八份落地）：if / elif / else / while 的条件为字面量常量时按真值表（§4.5）静态判定——常量真只发该分支（零条件零跳转），常量假整支（while 则整环）消除；`while true` 折叠为无条件循环、其后语句按真死循环消除（C-67 豁免就此取消）。判定在编译器层：AST 不变、只有产物字节变；死分支不编译（名字不占槽位、defer 不登记）。C-67 重写、C-69…C-75 新增、golden 新增 CF-01…CF-08（224 条） | [compiler-test-plan.md §4.11](compiler-test-plan.md)、[cpp/docs §5.11](../../cpp/docs/compiler-test-plan.md) |
| **OQ-1 条件真值表升格为语言契约**（2026-11-09）：表（null 永假；整数/浮点非零真；字符串/二进制数组非空真）写进 syntax-reference **§4.5 条件真值** 作为语言权威——运行期判定与解析期折叠同表；if / while 小节与 §4.4 折叠节补互指；vm-guide §8.2 保留 VM 侧陈述（HostFunction 标注为环境自定、不属于契约）；expr-optim §3.2 注明为编译期镜像 | [syntax-reference.md §4.5](syntax-reference.md)、[expr-optim.md §3.2](../../cpp/docs/expr-optim.md)、[vm-guide.md §8.2](vm-guide.md) |
| **OQ-8 defer 绑定语句及其符号**（2026-11-08，八份落地）：前向引用不报错、不被捕获，按隐式导出宿主变量处理；FileScope 同名报 `duplicate export`。C-58 重写、C-68 新增、DF-06 更新、DF-15 新增、golden 重生成 216 条 | [syntax-reference.md defer 小节](syntax-reference.md)、[compiler-test-plan.md §4.10](compiler-test-plan.md) |
| **defer 移植到全部八份实现**（2026-11-07，OQ-7）：golden 加 DF-01…DF-14，七份实现全部逐字节通过 | [compiler-test-plan.md §4.10](compiler-test-plan.md) |
| **死代码消除移植到全部八份实现**（2026-11-07，OQ-6）：golden 重生成（201→215 条），CM-44/51/52/53 分歧消除 | [compiler-test-plan.md §4](compiler-test-plan.md)、[cpp/docs §5.11](../../cpp/docs/compiler-test-plan.md) |
| defer 出口次序终版：**结算 → PushValue → Return**，Return 之后无死代码（2026-11-07，历经两次反转后定稿） | [compiler-test-plan.md §5.10](../../cpp/docs/compiler-test-plan.md) |
| 死代码消除：语句终止标志局部判定，四个消费点（2026-11-07） | [compiler-test-plan.md §5.11](../../cpp/docs/compiler-test-plan.md) |
| `^` 右结合（2026-10-22 定夺，接替同日左结合的初版） | [syntax-impl.md §5.3](syntax-impl.md) |
| 嵌套深度上限 256（Parser 与 STML 同语义，2026-10-30 / 11-02） | [syntax-impl.md §10.1](syntax-impl.md)、[parser-test-plan.md](../../cpp/docs/parser-test-plan.md) |
| demo 定位：教用法、输出不追求逐字节相同（2026-10-30） | 根 [README.md](../../README.md) 各 demo 小节 |
| BasicVM 定位三句话（不属于标准 / 会一直维护 / 基础虚拟机） | [basic-vm.md §1.1](../../cpp/docs/basic-vm.md) |
