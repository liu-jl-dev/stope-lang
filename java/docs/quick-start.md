# Java 实现快速上手

跨实现语义权威在 [`docs/zh-cn/syntax-reference.md`](../../docs/zh-cn/syntax-reference.md)，本页只讲 Java 侧动线。

## 编译一段 Stope 代码

```java
Opcode.CustomOpcodeConfig cfg = new Opcode.CustomOpcodeConfig();
Lexer lx = new Lexer("return 1 + 2;");
lx.custom = cfg;
Parser ps = new Parser(lx);
Ast.Prog tree = new Ast.Prog();
ps.parseProgram(tree);

Program prog = new Program();
new Compiler(prog, cfg).compile(tree, java.util.List.of());

BasicVM.State s = new BasicVM.State(prog);
s.run();
BasicVM.Value v = s.returns.get(0); // Integer(3)
```

折叠默认开启（`Parser.constFolding = true`）；深度上限 256（`Parser.maxDepth`）。

## 宿主函数

`BasicVM.Value.ofHostFn(ctx, (c, args) -> ...)` 造一个宿主函数值，塞进 `State.variables` 的某个槽位，或作为预导出传入 `Compiler.compile(tree, preExports)` 后按导出名找槽位。`Call` 指令调用它，参数整包以 `Value[]` 传入，返回值成为栈顶。

## 实参表

宿主实现 `BasicVM.Arguments`（`at(ctx, state, key)` / `num(ctx)`）并赋给 `State.args`、`State.argsCtx`。`argc` / `args[k]` 走这两个回调。

## 字符串与字节数组

`"…"` 是 String，`'…'` 是 BinArr。内部都用 Java `String` 表示，但**按 UTF-16 码元**编址：字符串下标 `"😀"[0]` 得 55357（高代理项），与 C++ `u16string` 一致。`BinArrParser.parse` 解析 `'…'` 内容（无前缀按 16 进制，b/o/d/x 切进制）。

## 测试与 demo

见 [`../README.md`](../README.md)。六个 demo（01/02/03/04/06/07）位于 `java/demo/`，其中 07 只编译 + 反汇编，06 运行宿主侧对象模型 + GC。

`java -cp java/out demo.Demo06` 演示 C++ demo06 的完整语义：类/方法/析构的 STML 装配、显式帧栈驱动（25 帧 × 20 步 + 帧边界 Collect）、引用计数级联、循环引用由标记清除兜底，以及属性 rvalue 读与链式读（`obj:name[obj:friend[p]]`）。实现在 `java/demo/gc06/`：通过 `State.customOps` 覆写 Assign/Call/At/Return 并在宿主侧做 `derefRValue`，不改 `java/stope/` 核心。详见 [gc](gc.md)。

## `.` 取成员（两种编译期语法糖）

`a.m` 默认降级为 `a["m"]`；开启 Prefix 模式后降级为 `__obj:at:m[a]`（前缀可配，默认
`__obj:at:`）。语言不定义对象模型，宿主自行解释产出的标识符。本实现配置入口：成员函数 `setMemberAccess(...)`，或构造参数 `new Compiler(out, cfg, memberAccess)`，
`memberAccess` 是 `Compiler.MemberAccessConfig`，`mode` 取 `Compiler.MemberAccessConfig.Mode.PREFIX`；反汇编用 `Debug.disasm(prog, null)`。

完整对照（两种模式 + 手写等价形式 + 自定义前缀，只编译 + 反汇编、不启动 VM）：
`bash java/build.sh && java -cp java/out demo.Demo07`，源码见 [`../demo/Demo07.java`](../demo/Demo07.java)。
词法规则、链式与赋值、golden 边界见 [跨实现契约](../../docs/zh-cn/member-sugar.md)。
