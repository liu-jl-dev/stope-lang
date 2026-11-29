# 宿主侧 OOP 对象模型（Zig 版）

`demo06` 展示 `obj:*` 域的 OOP 绑定：类属性 / 方法 / 构造器 / 析构器、方法绑定描述符、
以及「引用计数 + 标记清除」的生命期管理。权威实现与完整讲解在
[`cpp/docs/object-oriented.md`](../../cpp/docs/object-oriented.md)；跨实现内存管理对照在
[`docs/zh-cn/host-memory.md`](../../docs/zh-cn/host-memory.md)。

**Zig 没有独立的手动管理 demo05** —— 只提供 GC 版 `demo06`。与 Go/Rust 一样，Zig 的
`BasicVM` 只给出 `Value::Handle`（宿主引用），对象生命周期、描述符、方法调用全由宿主
自己实现 —— 这不是缺陷，而是 BasicVM「不解释宿主值」的设计边界（见
[`docs/zh-cn/vm-guide.md`](../../docs/zh-cn/vm-guide.md)）。

## demo06 怎么搭起来

- `Value.handle` 装一个 tagged cell（对象或描述符），`obj:*` 三开口由宿主替换
  `State.custom_ops` 的 `Assign(0)` / `Call(10)` / `At(11)` handler 实现；
  经文件级 `g_runtime` 指针桥接（BasicVM 无 user-data，与 C++ demo 同构）。
- 帧栈在宿主侧显式实现：每个方法调用一个独立 `State`，Call 时压帧、Return 时弹帧
  并回填返回值；`<delete>` 走同步旁路（级联/sweep 中间不让出执行权）。
- `self:<属性>` 走隐式导出：装配期把属性槽位绑定到对象字段，弹帧时经 `set_field`
  写回（引用计数照常维护）。
- 对象内存由 arena 统一回收；判死 = 跑 `<delete>` + 摘链 + 清字段。

模块地图与运行方式见 [`gc.md`](gc.md)。
