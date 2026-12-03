# Java 实现与 GC

Java 的 `java/stope/` 核心只提供基础虚拟机；**对象模型与 GC 由 demo06 在宿主侧实现**，不改 BasicVM。
完整演示见 `java -cp java/out demo.Demo06`（先 `bash java/build.sh`），源码在
[`../demo/Demo06.java`](../demo/Demo06.java) 与 [`../demo/gc06/`](../demo/gc06/)，语义权威在
[`cpp/docs/gc.md`](../../cpp/docs/gc.md) / [`cpp/demo/06-gc.cpp`](../../cpp/demo/06-gc.cpp)。

## 对象与描述符

- 业务对象与描述符都是 `Model.Obj`（继承 `Model.GcNode`），Handle 统一由
  `Value.ofHandle(obj)` 承载；VM 只做相等性比较，不解释、不回收。
- 属性/方法描述符 `classId = -2`，`fields = [Integer 成员 id, 绑定对象 Handle/Null]`；
  构造器描述符 `classId = -3`，`fields = [Integer 类 id, Integer 构造器下标]`。
- 描述符也算 GC 节点（与 C++ 一致，`collect freed` 才对齐）；装配期由宿主长期持有的
  描述符 `Pin`（永久 +1、Collect 恒标记），其余每次 `Bind` 新建、无人引用即成垃圾。
- 成员定位是两层整数查询：绑定对象自己的 `classId` 选类，`memberId` 查该类的
  `memberById`；`kind` 决定落到 `properties` 还是 `methods`，运行中零字符串比较。

## 三个开口 + 宿主侧 deref

Java 的 `BasicVM.State` 是 final，没有 API 虚表。`demo.gc06.HostApi.install(State)` 用
`State.customOps` 覆写内置 `Assign(0)/Call(10)/At(11)/Return(32)`；**每个新 State 都要装**
（入口帧、方法帧、`<delete>` 析构旁路帧）。`readOperand/atTop/storeBinary` 是 private，
handler 里用 `s.prog.opcodes.get(++s.i)` 读操作数，自己按栈下标取槽位；`step()/run()` 执行完
handler 后统一 `i++`。

- `At`：key 是右值，container 是绑定引用；`obj:<名>[p]` 产出新的绑定描述符。
- `Assign`：右值先 deref；Handle 目标写宿主字段，Identifier 目标写变量槽。
- `Call`：实参逐个 deref 后整包交给宿主函数或 `ObjectManager.call`；callee 槽先置
  `Null` 占位再压方法帧，弹帧时把 `returns[0]` 回填该槽（构造器帧直接写新对象）。
- `Return`：返回值 deref 后进 `returns`。
- `derefRValue(State, Value)`：只对「绑定属性描述符」（`classId=-2` 且 `fields[1]` 是对象
  Handle）解引用成字段值；业务对象/成员描述符/构造器描述符原样返回。用独立 `Value out`，
  出错时栈槽不变。这正是用例 3 的 `obj:age[p]` 与 `obj:name[obj:friend[p]]` 成立的原因。

## GC 策略（demo/gc06/ObjectAllocator.java）

- **引用计数**：`refCount = 字段引用（setField 精确维护）+ 根引用（安全点同步）`。
  VM 复制 Handle 不通知宿主，所以安全点扫描全部在册 State（`variables/stack/returns`）
  + 析构旁路 State，diff 出根增减。
- **先加后删**：新根先 +1，过期根才 -1；删除触发的级联发生在根集合刚刷新的瞬间，
  此时计数归零必然意味着 VM 侧再无 Handle，可立即级联释放。
- **标记清除兜底**：从 `pinned` 与 `rootSet` 迭代标记字段图，未标记者 sweep；
  `dead` 标志挡住级联与 sweep 的重叠，`trash` 延迟冲刷保证名单里的指针不悬空。
- **析构**：回收前回调 `<delete>`，此时字段还完整可读；描述符静默跳过。
- **驱动**：`Runtime.runSteps(20)` 每帧最多 20 条指令，帧边界不消耗步数；每 25 帧
  `Collect` 一次（循环引用在此破环），随后 `RunAll` + 最后一次 `Collect` + `ReportAlive`。

输出前 9 行与 C++ demo06 实测一致；末尾 `[gc] alive: 0 object(s), 3 descriptor(s), root set 0` /
`[gc] no roots: everything reachable has been freed`。
