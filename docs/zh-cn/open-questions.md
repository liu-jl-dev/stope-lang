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
| OQ-11 | **是否给语言增加 `.` 取成员语法，以及三种访问模式** | 现状语言无 `.`；基础设施已具备：`AtExpr`/`At` 可带任意 key，`opAt` 对 Handle 容器转发 `HandleAt(s, container, key, out)`，`opAssign` 对 Handle 左值转发 `HandleAssign`。候选三态枚举 `MemberAccessMode::{Sugar, PreferIndex, Strict}`：**模式1 默认语法糖**——`.m` 降级为 `AtExpr(a, [StringExpr("m")])`，产物与 `a["m"]` 逐字节一致，AST 节点类型不变、VM/opcode/golden 全不动，只改十份词法与语法层（注意 `lexer.cpp` 的 `.5` 小数规则：`.` + 标识符才算成员）；**模式2 优化**——有对象模型参数、接收者类型已知、字段在类排布里时把 key 压成整数，任一环不确定回退字符串 key；**模式3 严格**——只认已知对象类型，Unknown / 字段缺失 / 非对象值编译期报错，无模型参数则 `Compile` 直接返回配置错误。语义边界：模式1 与模式2 必须等价，要求宿主保证 `HandleAt(h, "x")` ≡ `HandleAt(h, index("x"))`，编译器无法验证、责任在宿主；模式3 是主动选择更严格的方言，语义收紧属预期。**与 demo05/06 模型冲突**：其 `ObjectManager::At` 是「成员描述符 [对象]」方向（handle 必须为描述符、key 必须为对象 Handle），字符串 key 会报 `not a member.`；候选 ①扩展宿主 `HandleAt` 支持「对象 + 字符串 key」按类名查字段，②参数提供「类 + 字段 → 描述符名」映射，编译期把 `.m` 改写为现有描述符访问（更贴合 demo，但已非语法糖）。跨实现边界：模式1 纳入标准、十份同步；模式2/3 属各实现扩展，golden 基准固定模式1、不进跨实现产物 diff（同 `preExports` 先例） | 倾向先做模式1；模式2/3 待 OQ-12 的类型来源与对象模型形态定夺后再议；demo 冲突倾向候选①（扩展宿主 `HandleAt`），使模式1 在 demo 可用 |
| OQ-12 | **编译期类型追踪是否依赖对象模型参数，以及类型信息来源** | 接 OQ-11 模式2/3：不同类必有不同成员排布（demo06 的 `Class::memberById` 按对象自身 `classId` 选类，同名成员落在不同位置），故编译期压正确整数下标必须知道接收者类名。三层结论：①**追踪框架不依赖参数**——`int`/`float`/`string`/`binarr`/`null` 可由字面量与运算推导，对常量传播等优化独立有用；②**追踪结果对 `.` 有用则依赖参数**——VM 的 `Type::Handle` 不携带类型名，只有参数能提供「类 → 字段排布」这一维；③**类型信息来源三候选**：宿主注入（构造器名 → 类、方法签名、preExports 带类型）／显式类型标注（`let a: Sprite`，改语言语法）／数据流追踪（动态语言频繁降 Unknown）。根来源现成可用：demo06 的构造器描述符已携带 **[类 id, 方法下标]**（`NewCtorDesc`），`Call` 见 `kCtorDescClass` 即 `NewObject(cls.id)`，调用点可静态确定返回类；但方法返回对象无法继续追踪——`Method`（`Class.hpp`）无返回类型字段、`Class::properties` 只有名字无类型，故参数须从「字段名 → 下标」升级为完整 schema（类 → 字段 `{下标, 类型}` / 方法 `{返回类型}` / 构造器 → 类），此时参数已由「优化提示」变成「类声明」，模式3 实为强制使用该 schema。回退策略：参数缺失 / 类型 Unknown / 字段不在排布，任一环不确定即降 Unknown → 字符串 key，保证开启优化不会拒绝模式1 能编译的源码；`strict` 只检查「已知类型的字段是否在排布里」，对 Unknown 与非对象值不报错，避免误伤合法动态用法；决策粒度是**每个访问点**而非每个变量，同一变量不同路径可压不同 key（每条 `At` 自带 key，无需全局一致）；类型污染（`let a = sprite; a = 42; a.x;`）自然降级 | 倾向宿主类型提示为第一版（契合宿主注入架构、不改语言语法）；参数升级为完整 schema；暂不做类型标注与数据流追踪；Unknown 一律回退语法糖 |

## 2. 已定夺未落地

（空）

## 3. 已否决

| 编号 | 问题 | 否决理由（日期） |
| --- | --- | --- |
| OQ-9 | **局部常量省略 Assign（let 常量的常量传播）** | **否决（2026-11-08，用户拍板）**。`Assign` 常量还有另一层含义：**将常量从常量表加载到 State 的局部槽**——槽位必须真正持有该值，后续 `PushValue` 读槽位才有意义。省略 Assign 意味着槽位从未持有值，uniform 槽位模型（槽位 = 值的唯一事实来源）被打破；此前为 sound 推演的两态机 + while 入口 flush + if 链尾同步块等复杂机制，全部是在为打破这一层含义买单。性能上同样不占优：`PushValue(槽)` 与 `PushInt(池)` 同为一次下标读 + 入栈（basic_vm.hpp 的 opPushValue / opPushInt），整数常量路径甚至更省（跳过 `Value::Copy` 的类型分派），物化进槽位是纯语义动作而非缓存优化。问题就此关闭 |

## 4. 已落地（索引）

| 决定（日期） | 详情在哪 |
| --- | --- |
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
