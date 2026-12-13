# `.` 取成员：两种编译期语法糖

> 跨实现契约。C++ 实现笔记见 [`cpp/docs/member-sugar.md`](../../cpp/docs/member-sugar.md)；
> 设计定夺见 [`open-questions.md`](open-questions.md) OQ-11；教学 demo 是
> `cpp/demo/07-member-sugar.cpp`（目标 `demo07`）。

## 一句话

语言本身**没有对象模型**，也没有「字段访问」语义。`.` 只是编译期的**名字改写**：
把 `a.name` 这句中性的「谁的哪个成员」，按编译设置降级成两条已有的 `At` 路径之一。
运行时 `__obj:at:name` 是什么、该怎么解释，全是宿主的事——编译器不校验、不报错。

## 词法与语法

- 词法纯前瞻：`.` 后紧跟数字才是小数（`.5`）；其余（单独 `.`、`.e5`、`._`、
  标识符起始）出 `Dot` token。数字开头的小数（`1.`、`1..2`）不受影响。
- 冒号是标识符内部字符，在词法层就被 `scanIdent` 吞进单个 `Ident` token，因此
  **冒号比点号结合更紧**：`a:b.c` → `Member(Ident(a:b); c)`，`a.b:c` →
  `Member(Ident(a); b:c)`。成员名载荷可带冒号段。
- Parser 只产中性节点 `MemberExpr{container, name}`；`name` 是字符串，不是表达式。
  AST 形状串统一为 `Member(container; name)`。`Dot` 的优先级与 `(` / `[` 同级（Paren）。

## 两种模式

| mode | 前缀 | `a.name` 的产物 | 等价手写 |
| --- | --- | --- | --- |
| `Subscript`（默认） | 不用 | `At(a, String("name"))` | `a["name"]` |
| `Prefix` | `prefix`（默认 `__obj:at:`） | `At(Ident(prefix + "name"), [a])` | `__obj:at:name[a]` |

两个关键点：

1. **container / key 是反的**。默认模式容器是 `a`、key 是字符串；前缀模式容器是
   导出标识符 `__obj:at:name`、key 是 `a`。所以切换必须在 Compiler，不能在 Parser。
2. **每种模式必须与手写形式逐字节一致**。这条契约由各实现本地单测守住；默认模式的
   `a.m` / `a.b.c` / `a:b.c` / `a.b:c` / `a.m = 1` 另进共享 `golden.txt`（F-19…F-23）。
   **Prefix 模式不进共享 golden**——它是编译选项，golden 基准固定默认配置。

前缀由编译设置提供，默认 `__obj:at:`（`at` 对齐 C++ `vector::at` / `map::at` 的
容器取元素语义，双下划线作保留前缀避开用户标识符），可改成任意字符串（如 `my:at:`）。
它与对象模型无关：编译器只拼前缀 + 名字生成标识符，宿主拿到后怎么解释是宿主的事。

## 降级算法（各实现统一）

```
MemberExpr(container, name):
  Subscript: Visit(container); Visit(StringExpr(name))
  Prefix:    Visit(IdentExpr(prefix + name)); Visit(container)
  emit At(1); stack--
```

必须委托现有 `Visit` / `StringExpr` / `IdentExpr` / `At` 路径，不自己拼字节码；
defer 载荷会重编译 AST，所以临时节点由编译器自己构造、不消费原节点。

## 各实现配置入口

配置统一走**成员函数 setter**：`SetMemberAccess` / `SetCustomOpcodes`（各语言大小写
惯例不同）。加新配置 = 加一个 setter，构造器与 Reset 签名不变。构造参数形式保留
兼容，旧调用必须继续编译；Prefix 两种写法都合法。

| 实现 | 成员函数（推荐） | 构造参数（保留兼容） |
| --- | --- | --- |
| C++ | `SetMemberAccess(ma)` / `SetCustomOpcodes(custom)` | `Compiler(custom, ma)` / `Reset(custom, ma)` |
| GDScript | `set_member_access(ma)` / `set_custom_opcodes(custom)` | `_init(custom, member_config)` / `reset(custom, member_config)` |
| Node.js | `setMemberAccess(ma)` / `setCustomOpcodes(custom)` | `new Compiler(custom, memberAccess)` |
| C# | `SetMemberAccess(ma)` / `SetCustomOpcodes(custom)` | `new Compiler(custom, ma)` / `Reset(custom, ma)` |
| Python | `set_member_access(ma)` / `set_custom_opcodes(custom)` | `Compiler(custom, member_access)` / `reset(...)` |
| Rust | `set_member_access(ma)` / `set_custom_opcodes(custom)` | `new_with_member_access` / `new(custom)` / `reset(...)` |
| Lua | `set_member_access(ma)` / `set_custom_opcodes(custom)` | `Compiler.new(custom, member_access)` / `reset(...)` |
| Go | `SetMemberAccess(ma)` / `SetCustomOpcodes(custom)` | `NewCompiler(custom, memberAccess...)` / `Reset(...)` |
| Zig | `setMemberAccess(ma)` / `setCustomOpcodes(custom)` | `Compiler.init(...)` / `initWithMemberAccess(...)` |
| Java | `setMemberAccess(ma)` / `setCustomOpcodes(cfg)` | `new Compiler(out, cfg, memberAccess)`（两参构造保留默认） |

曾经短暂引入过聚合配置对象 `CompilerConfig`，已撤回：它在本项目只有两三项配置、
没有整体复制传递的场景，收益抵不上新类型 + 重载 + Java `null` 歧义的成本。

## 链式与赋值

链式 `a.b.c` 两种模式各自与嵌套手写形式逐字节一致：

- 默认：`At(At(a, "b"), "c")` ≡ `a["b"]["c"]`
- 前缀：`At(__obj:at:c, At(__obj:at:b, a))` ≡ `__obj:at:c[__obj:at:b[a]]`

赋值左值 `a.name = 1` 同样成立：`At` 的绑定描述符作左值时走 `Assign` 的宿主写回路径。
链末尾的 rvalue 读（把 `obj:name[p]` 当值传给 `println`）是另一件事：C++ 的 BasicVM
用第四个宿主开口 `HandleDeref` 解决，见 [`cpp/docs/basic-vm.md`](../../cpp/docs/basic-vm.md) §3；
其余九份目前仍只有三个宿主开口。

## golden 与 demo07

- `golden_lex.txt`：LEX-P-10 / LEX-P-11 两条冒号点号混合词法用例（总数 155）。
- `golden.txt`：F-19…F-23 五条默认模式语法 / 产物用例（总数 229）。
- `demo07` 是**教程**：它编译同一份源码两次，打印两种模式的反汇编，不跑 VM。
  重新生成下面的输出：`cmake --build cpp/build --target demo07 && ./cpp/build/demo07`。

### 各实现 demo07 运行命令

| 实现 | 命令 |
| --- | --- |
| C++ | `cmake --build cpp/build --target demo07 && ./cpp/build/demo07` |
| GDScript | `godot --headless --path gdscript res://demo/demo_07.tscn` |
| Node.js | `cd nodejs && node demo/07-member-sugar.js` |
| C# | `dotnet run --project csharp/demo/07-member-sugar` |
| Python | `py python/demo/07-member-sugar.py` |
| Rust | `cd rust && cargo run --bin demo07` |
| Lua | `lua lua/demo/07-member-sugar.lua` |
| Go | `cd go && go run ./cmd/demo07` |
| Zig | `cd zig && zig build --build-file build.zig demo07` |
| Java | `bash java/build.sh && java -cp java/out demo.Demo07` |

各实现输出以教学清晰为准，不要求逐字节相同；本节下方保留 C++ 的完整输出作为规范样例。

### demo07 完整输出

```text
源码：
    a.name;
    a.name = 1;
    a.friend.name;

========== 1. 默认 Subscript：a.name → a["name"] ==========
[0]     PushValue  0
[2]     PushString 0
[4]     At         1
[6]     Pop        
[7]     PushValue  0
[9]     PushString 0
[11]    At         1
[13]    PushInt    0
[15]    Assign     
[16]    PushValue  0
[18]    PushString 1
[20]    At         1
[22]    PushString 0
[24]    At         1
[26]    Pop        
variables:
  "a"
int consts:
  1
float consts:

string consts:
  "name"
  "friend"
binary array consts:
max return num: 0
required stack size: 2

========== 2. Prefix：a.name → __obj:at:name[a] ==========
[0]     PushValue  0
[2]     PushValue  1
[4]     At         1
[6]     Pop        
[7]     PushValue  0
[9]     PushValue  1
[11]    At         1
[13]    PushInt    0
[15]    Assign     
[16]    PushValue  0
[18]    PushValue  2
[20]    PushValue  1
[22]    At         1
[24]    At         1
[26]    Pop        
variables:
  "__obj:at:name" "a" "__obj:at:friend"
int consts:
  1
float consts:

string consts:
binary array consts:
max return num: 0
required stack size: 3

========== 3. 手写形式对照（产物应与上面逐字节相同） ==========
-- a["name"] 等 --
[0]     PushValue  0
[2]     PushString 0
[4]     At         1
[6]     Pop        
[7]     PushValue  0
[9]     PushString 0
[11]    At         1
[13]    PushInt    0
[15]    Assign     
[16]    PushValue  0
[18]    PushString 1
[20]    At         1
[22]    PushString 0
[24]    At         1
[26]    Pop        
variables:
  "a"
int consts:
  1
float consts:

string consts:
  "name"
  "friend"
binary array consts:
max return num: 0
required stack size: 2
-- __obj:at:name[a] 等 --
[0]     PushValue  0
[2]     PushValue  1
[4]     At         1
[6]     Pop        
[7]     PushValue  0
[9]     PushValue  1
[11]    At         1
[13]    PushInt    0
[15]    Assign     
[16]    PushValue  0
[18]    PushValue  2
[20]    PushValue  1
[22]    At         1
[24]    At         1
[26]    Pop        
variables:
  "__obj:at:name" "a" "__obj:at:friend"
int consts:
  1
float consts:

string consts:
binary array consts:
max return num: 0
required stack size: 3

========== 4. 自定义前缀 my:at: ==========
[0]     PushValue  0
[2]     PushValue  1
[4]     At         1
[6]     Pop        
variables:
  "my:at:name" "a"
int consts:

float consts:

string consts:
binary array consts:
max return num: 0
required stack size: 2

说明：本 demo 只产出字节码，不启动 VM。前缀模式产出的 __obj:at:name
      是导出标识符，需宿主自行绑定；参见 demo05 / demo06 的对象模型。
```
