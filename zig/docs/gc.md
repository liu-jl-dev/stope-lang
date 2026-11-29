# 宿主侧垃圾回收（Zig 版）

`demo06` 展示宿主如何自建「引用计数 + 标记清除」，管理 `obj:*` 域的对象生命期。
语义权威在 [`cpp/docs/gc.md`](../../cpp/docs/gc.md)，跨实现对照在
[`docs/zh-cn/host-memory.md`](../../docs/zh-cn/host-memory.md)；本文只讲 Zig 侧的动线。

## 运行

```bash
zig build --build-file zig/build.zig 06-gc
# 或：./zig/zig-out/bin/06-gc（demos step 也会运行全部五个 demo）
```

脚本语法与其它实现逐字一致：`Person:New("Tom", 18)` 构造、`obj:friend[p] = null`
字段覆盖触发级联、没有 `obj:delete` / `gc:Collect`——裁决时机在宿主的帧循环里
（每 25 帧一次 Collect）。

## 模块地图

| 文件 | 职责 |
| --- | --- |
| `demo/06-gc.zig` | STML 文档、装配、帧边界驱动与收尾诊断 |
| `demo/06-gc/object.zig` | 对象（gc 头）+ 描述符 + Handle 的 tagged cell |
| `demo/06-gc/gc.zig` | `Allocator`：侵入式链表、引用计数、安全点根同步、标记清除 |
| `demo/06-gc/runtime.zig` | 显式帧栈 + `obj:*` 三开口（`custom_ops` 替换）+ 同步析构旁路 |
| `demo/06-gc/doc_visitor.zig` | STML → 类与函数（编译、`self:` 链接） |
| `demo/06-gc/classes.zig` | 静态结构（ClassInfo / MethodInfo / FunctionInfo） |

## ★ Zig 特有的两点

1. **Handle 三开口靠 `custom_ops` 替换**：BasicVM 的 `Value.Handle` 是裸宿主引用，
   VM 不解释、不引用计数，也没有 user-data。demo 替换 `State.custom_ops` 的
   `Assign(0)` / `Call(10)` / `At(11)` handler，经一个文件级 `g_runtime` 指针桥接到
   `Runtime`（与 C++ demo 的静态指针桥接同构）。库本身零改动，6 种值不变。
2. **内存由 arena 统一回收**：Zig 无 GC、无 RAII 析构——判死 = 跑 `<delete>` +
   摘链 + 清字段，内存随 arena 一起回收（对齐 Rust 的 Rc 模型：判死时机确定，
   内存随后回收）。不会地址复用，因此不存在悬空指针别名问题。

## 两种驱动

- **限步**：`runSteps(20)` 每帧最多 20 条指令，帧间是宿主的逻辑帧；每 25 帧
  `collect` 一次——循环引用在这里被破环。单步调试把 20 改成 1。
- **直接**：`runAll()` 一口气跑到帧栈清空——裁决点只剩帧边界那次 collect 与
  收尾的根同步。demo 先限步 25 帧，再直接跑完。

输出的诊断行 `[gc] frame slice 25: collect freed N` 与 `[gc] N alive, M root(s)`
对应 C++/Rust 的同类诊断，便于对照。
