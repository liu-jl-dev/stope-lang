#include "test_vm_common.hpp"

#include <cstdio>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#ifdef _WIN32
#include <Windows.h>
#endif

namespace Stope {
namespace Test {

inline int g_total = 0;
inline int g_failed = 0;

inline void section(const char* name) {
  printf("\n-- %s\n", name);
}

inline void check(bool ok,
                  const char* id,
                  const std::string& expr,
                  const std::string& detail) {
  ++g_total;
  if (ok)
    return;
  ++g_failed;
  printf("  FAIL [%s] %s\n         %s\n", id, expr.c_str(), detail.c_str());
}

// 每个用例的统一前置检查：编译通过、运行无错、确实跑过
inline bool healthy(const VmResult& r, const char* id) {
  check(r.compiled, id, "compiled without error", vmDetail(r));
  check(r.ran, id, "Run() executed", vmDetail(r));
  check(!r.runError, id, "no runtime error", vmDetail(r));
  return r.compiled && r.ran && !r.runError;
}

// ==================== V-01…V-10 Return 不依赖解引用 ====================
// 2026-10-22 删掉 ReplaceTopValues / GetValueTop 之后，Return 的每个表达式
// 都由编译器保证是「值」。这一组钉住这条约束。
void runReturnCases() {
  section("V-01…V-06 Return");

  {  // V-01 返回字面量
    VmResult r;
    runSrc(u"return 7;", r);
    if (healthy(r, "V-01")) {
      check(r.retType == BasicVM::Value::Type::Integer, "V-01",
            "return type is Integer", vmDetail(r));
      check(r.retInt == 7, "V-01", "return == 7", vmDetail(r));
      check(r.stackLeft == 1, "V-01", "stack keeps 1 return value",
            vmDetail(r));
    }
  }
  {  // V-02 返回变量（核心：以前靠 ReplaceTopValues 解引用）
    VmResult r;
    runSrc(u"let a = 42; return a;", r);
    if (healthy(r, "V-02")) {
      check(r.retType == BasicVM::Value::Type::Integer, "V-02",
            "return type is Integer, not Identifier", vmDetail(r));
      check(r.retInt == 42, "V-02", "return == 42", vmDetail(r));
    }
  }
  {  // V-03 返回多个变量，顺序不能乱
    VmResult r;
    runSrc(u"let a = 7; let b = 8; return a, b;", r);
    if (healthy(r, "V-03")) {
      check(r.returns.size() == 2, "V-03", "2 return values", vmDetail(r));
      if (r.returns.size() == 2) {
        check(r.returns[0].type == BasicVM::Value::Type::Integer &&
                  r.returns[0].data.integer == 7,
              "V-03", "returns[0] == 7", vmDetail(r));
        check(r.returns[1].type == BasicVM::Value::Type::Integer &&
                  r.returns[1].data.integer == 8,
              "V-03", "returns[1] == 8", vmDetail(r));
      }
    }
  }
  {  // V-04 返回值是表达式
    VmResult r;
    runSrc(u"let a = 3; return a * 4;", r);
    if (healthy(r, "V-04"))
      check(r.retInt == 12, "V-04", "return == 12", vmDetail(r));
  }
  {  // V-05 返回字符串变量（句柄必须活着）
    VmResult r;
    runSrc(u"let s = \"hello\"; return s;", r);
    if (healthy(r, "V-05")) {
      check(r.retType == BasicVM::Value::Type::String, "V-05",
            "return type is String", vmDetail(r));
      check(r.retStr == "hello", "V-05", "return == \"hello\"", vmDetail(r));
    }
  }
  {  // V-06 返回 BinArr 变量
    VmResult r;
    runSrc(u"let b = 'x 41 42'; return b;", r);
    if (healthy(r, "V-06")) {
      check(r.retType == BasicVM::Value::Type::BinArr, "V-06",
            "return type is BinArr", vmDetail(r));
      check(r.retStr == "AB", "V-06", "binarr == 0x41 0x42", vmDetail(r));
    }
  }
}

// ==================== V-07…V-13 At 不依赖解引用 ====================
// opAt 原来用 GetValueTop 取容器和键；删掉之后要求两者都已是值。
void runAtCases() {
  section("V-07…V-13 At");

  {  // V-07 String 字面量索引
    VmResult r;
    runSrc(u"return \"abc\"[1];", r);
    if (healthy(r, "V-07"))
      check(r.retInt == 'b', "V-07", "string[1] == 'b'(98)", vmDetail(r));
  }
  {  // V-08 String 变量索引（核心：容器是 PushValue）
    VmResult r;
    runSrc(u"let s = \"abc\"; return s[2];", r);
    if (healthy(r, "V-08"))
      check(r.retInt == 'c', "V-08", "s[2] == 'c'(99)", vmDetail(r));
  }
  {  // V-09 BinArr 字面量索引
    VmResult r;
    runSrc(u"return 'x 41 42 43'[1];", r);
    if (healthy(r, "V-09"))
      check(r.retInt == 0x42, "V-09", "binarr[1] == 0x42", vmDetail(r));
  }
  {  // V-10 BinArr 变量索引
    VmResult r;
    runSrc(u"let b = 'x 41 42 43'; return b[2];", r);
    if (healthy(r, "V-10"))
      check(r.retInt == 0x43, "V-10", "b[2] == 0x43", vmDetail(r));
  }
  {  // V-11 索引结果参与算术（At 的输出必须是值）
    VmResult r;
    runSrc(u"let s = \"abc\"; return s[0] + 1;", r);
    if (healthy(r, "V-11"))
      check(r.retInt == 'a' + 1, "V-11", "s[0]+1 == 98", vmDetail(r));
  }
  {  // V-12 索引结果赋给变量
    VmResult r;
    runSrc(u"let s = \"abc\"; let c = s[1]; return c;", r);
    if (healthy(r, "V-12"))
      check(r.retInt == 'b', "V-12", "c == 'b'", vmDetail(r));
  }
  {  // V-13 索引嵌套：容器本身是索引结果
    VmResult r;
    runSrc(u"let s = \"abcdef\"; return s[s[0] - 97 + 2];", r);
    if (healthy(r, "V-13"))
      check(r.retInt == 'c', "V-13", "s[s[0]-97+2] == 'c'", vmDetail(r));
  }
}

// ==================== V-14…V-22 二元运算 / Assign / Call ====================
void runBinaryAndAssign() {
  section("V-14…V-22 Binary / Assign / Call");

  {  // V-14 Add 两侧都是变量
    VmResult r;
    runSrc(u"let a = 3; let b = 4; return a + b;", r);
    if (healthy(r, "V-14"))
      check(r.retInt == 7, "V-14", "a+b == 7", vmDetail(r));
  }
  {  // V-15 三元相加（结合性 + 栈序）
    VmResult r;
    runSrc(u"let a = 1; let b = 2; let c = 3; return a + b + c;", r);
    if (healthy(r, "V-15"))
      check(r.retInt == 6, "V-15", "a+b+c == 6", vmDetail(r));
  }
  {  // V-16 字符串拼接
    VmResult r;
    runSrc(u"let a = \"ab\"; let b = \"cd\"; return a + b;", r);
    if (healthy(r, "V-16"))
      check(r.retStr == "abcd", "V-16", "\"ab\"+\"cd\" == \"abcd\"",
            vmDetail(r));
  }
  {  // V-17 BinArr 拼接
    VmResult r;
    runSrc(u"let a = 'x 41'; let b = 'x 42'; return a + b;", r);
    if (healthy(r, "V-17"))
      check(r.retStr == "AB", "V-17", "binarr concat == 0x41 0x42",
            vmDetail(r));
  }
  {  // V-18 Assign 右值是变量（不能变成别名）
    VmResult r;
    runSrc(u"let a = 11; let b = a; a = 99; return b;", r);
    if (healthy(r, "V-18"))
      check(r.retInt == 11, "V-18", "b still 11 after a=99", vmDetail(r));
  }
  {  // V-19 链式赋值依赖值语义
    VmResult r;
    runSrc(u"let a = 1; let b = 2; b = a; return a + b;", r);
    if (healthy(r, "V-19"))
      check(r.retInt == 2, "V-19", "a+b == 2", vmDetail(r));
  }
  {  // V-20 赋值右侧是表达式
    VmResult r;
    runSrc(u"let a = 5; let b = a + a; return b;", r);
    if (healthy(r, "V-20"))
      check(r.retInt == 10, "V-20", "b == 10", vmDetail(r));
  }
  {  // V-21 一元运算
    VmResult r;
    runSrc(u"let a = 5; return -a;", r);
    if (healthy(r, "V-21"))
      check(r.retInt == -5, "V-21", "-a == -5", vmDetail(r));
  }
  {  // V-22 比较
    VmResult r;
    runSrc(u"let a = 5; return a > 3;", r);
    if (healthy(r, "V-22"))
      check(r.retInt == 1, "V-22", "a>3 == 1", vmDetail(r));
  }
}

// ==================== V-23…V-26 控制流 + 栈平衡 ====================
void runControlFlow() {
  section("V-23…V-26 Control flow / stack balance");

  {  // V-23 if / else 走真分支
    VmResult r;
    runSrc(u"let a = 5; if a > 3 { a = 1; } else { a = 2; } return a;", r);
    if (healthy(r, "V-23"))
      check(r.retInt == 1, "V-23", "then branch: a == 1", vmDetail(r));
  }
  {  // V-24 if / else 走假分支
    VmResult r;
    runSrc(u"let a = 1; if a > 3 { a = 1; } else { a = 2; } return a;", r);
    if (healthy(r, "V-24"))
      check(r.retInt == 2, "V-24", "else branch: a == 2", vmDetail(r));
  }
  {  // V-25 while 累加
    VmResult r;
    runSrc(
        u"let i = 0; let sum = 0;"
        u"while i < 5 { sum = sum + i; i = i + 1; }"
        u"return sum;",
        r);
    if (healthy(r, "V-25"))
      check(r.retInt == 10, "V-25", "sum of 0..4 == 10", vmDetail(r));
  }
  {  // V-26 短路求值不能把栈搞歪。
     // 注意 `or` 是**逻辑或**，结果固定是 0/1，不是「返回第一个真值操作数」。
    VmResult r;
    runSrc(u"let a = 0; return a or 5;", r);
    if (healthy(r, "V-26"))
      check(r.retType == BasicVM::Value::Type::Integer && r.retInt == 1, "V-26",
            "0 or 5 == 1 (logical, not 5)", vmDetail(r));
  }
  {  // V-26b 逻辑且
    VmResult r;
    runSrc(u"let a = 3; return a and 0;", r);
    if (healthy(r, "V-26b"))
      check(r.retType == BasicVM::Value::Type::Integer && r.retInt == 0,
            "V-26b", "3 and 0 == 0", vmDetail(r));
  }
}

// ==================== V-27…V-30 栈上不留 Identifier ====================
// 这是本次删掉两个辅助函数的前提条件：编译器保证栈里只有值。
void runNoIdentifierLeft() {
  section("V-27…V-30 Stack has no Identifier left");

  struct {
    const char* id;
    std::u16string src;
  } cases[] = {
      {"V-27", u"let a = 1; return a + 1;"},
      {"V-28", u"let s = \"abc\"; return s[0];"},
      {"V-29", u"let a, b; a = 1; b = a; return b;"},
      {"V-30", u"let i = 0; while i < 3 { i = i + 1; } return i;"},
  };
  for (auto& c : cases) {
    VmResult r;
    runSrc(c.src, r);
    if (!healthy(r, c.id))
      continue;
    // Run() 结束时（Return 之后）栈上只剩返回值，它们必须都是真值
    bool anyIdentifier = false;
    for (auto& v : r.returns)
      if (v.type == BasicVM::Value::Type::Identifier)
        anyIdentifier = true;
    check(!anyIdentifier, c.id, "no Identifier among return values",
          vmDetail(r));
  }
}

// ==================== V-31…V-34 Step() 与 Run() 等价 ====================
// Step() 从 2026-10-28 起才有实现（之前只有声明，谁调都是链接错误）。这组把两条
// 驱动路径钉在一起：同一份源码，Run 一次跑完 vs Step 逐条走到停机，返回值、停机
// 位置、错误都必须一致。Step 的三个约定见 basic_vm.hpp 里的注释。
void runStepCases() {
  section("V-31…V-34 Step() vs Run()");

  struct {
    const char* id;
    std::u16string src;
    bool expectError;
    bool checkSteps;  // 顺序执行才有「步数 == 指令条数」，带循环的不成立
  } cases[] = {
      // 顺序执行：步数应当正好等于指令条数（不含操作数）
      {"V-31", u"let a = 1; let b = 2; return a + b;", false, true},
      // 带回边：If / GoTo 会改 i，同一条指令会被反复执行，只比终态
      {"V-32", u"let i = 0; while i < 3 { i = i + 1; } return i;", false,
       false},
      // 运行期出错（null 不参与算术）：两条路径停在同一条指令上；出错是提前停，
      // 步数同样不可预知
      {"V-33", u"let x; return 1 + x;", true, false},
      // 只有一条指令就 return：Step 一次就结束，越界后不得再动
      {"V-34", u"return 7;", false, true},
  };

  for (auto& c : cases) {
    VmResult r;
    runSrc(c.src, r);
    StepTrace t;
    runSrcByStep(c.src, t);

    if (!r.compiled || !t.compiled) {
      check(false, c.id, "compiled without error",
            vmDetail(r) + "\n         step:" + vmStepDetail(t));
      continue;
    }
    check(r.runError == t.hitError, c.id, "Run and Step agree on outcome",
          vmDetail(r) + "\n         step:" + vmStepDetail(t));
    check(r.finalI == t.finalI, c.id, "same instruction pointer at stop",
          vmDetail(r) + "\n         step:" + vmStepDetail(t));
    check(r.runErrors == t.errors, c.id, "same errors",
          vmDetail(r) + "\n         step:" + vmStepDetail(t));
    check(
        r.retType == t.retType && r.retInt == t.retInt && r.retStr == t.retStr,
        c.id, "same return value",
        vmDetail(r) + "\n         step:" + vmStepDetail(t));

    if (!c.expectError) {
      check(t.postEndNoop, c.id,
            "Step() after the end is a no-op returning Success",
            vmStepDetail(t));
      if (c.checkSteps)
        check(t.steps == t.instCount, c.id,
              "one Step per instruction (no operands counted)",
              vmStepDetail(t));
      check(t.firstI > 0, c.id, "first Step() moves i forward",
            vmStepDetail(t));
    } else {
      check(t.errorRepeatDelta == 0, c.id,
            "Step() in error state adds no error", vmStepDetail(t));
    }
  }
}

// ==================== V-35…V-40 defer ====================
// defer 的语义权威在 syntax-reference §3.2：块作用域触发、编译期拼接
// （零新指令）、LIFO、载荷在退出点读变量当前值、名字绑定冻结在 defer
// 语句处、结算先于返回值求值（defer 可以影响返回值）。这组用例逐条锁
// 行为，不做编译期断言（那些在 test_compiler）。
void runDeferCases() {
  section("V-35…V-40 defer");

  {  // V-35 当前值：退出时读 x 的最终值，不是 defer 处的快照
    VmResult r;
    runSrc(u"let x = 1; let got = 0; defer got = x; x = 2; return got;", r);
    if (healthy(r, "V-35"))
      check(r.retInt == 2, "V-35", "defer reads x at exit -> 2", vmDetail(r));
  }
  {  // V-36 LIFO：后登记的先执行。两个载荷都读 n==0 并自增——
     //   后登记的看到 n==0 置 order=2；先登记的看到 n 已是 1 跳过。
    VmResult r;
    runSrc(u"let n = 0; let order = 0;"
           u"defer { if n == 0 { order = 1; } n = n + 1; };"
           u"defer { if n == 0 { order = 2; } n = n + 1; };"
           u"return order;",
           r);
    if (healthy(r, "V-36"))
      check(r.retInt == 2, "V-36", "LIFO: later-registered runs first",
            vmDetail(r));
  }
  {  // V-37 循环体块的 defer 每轮块尾执行一次，读当轮的 i（自增后的值）
    VmResult r;
    runSrc(u"let sum = 0; let i = 0;"
           u"while i < 3 { defer sum = sum + i; i = i + 1; }"
           u"return sum;",
           r);
    if (healthy(r, "V-37"))
      check(r.retInt == 6, "V-37", "per-iteration exit, current i -> 1+2+3",
            vmDetail(r));
  }
  {  // V-38 冻结名字绑定：载荷绑定 defer 处可见的外层 msg（值 1），
     //   不是块内后来遮蔽的同名变量（值 3）
    VmResult r;
    runSrc(u"let msg = 1; let got = 0;"
           u"{ defer got = msg; let msg = 2; msg = 3; }"
           u"return got;",
           r);
    if (healthy(r, "V-38"))
      check(r.retInt == 1, "V-38",
            "frozen binding: payload reads outer msg", vmDetail(r));
  }
  {  // V-39 结算先于返回值求值（与块退出同序：先结算、再做退出动作）——
     //   defer 可以影响返回值，类似 Go 的具名返回值
    VmResult r;
    runSrc(u"let x = 0; defer x = 5; return x;", r);
    if (healthy(r, "V-39"))
      check(r.retInt == 5, "V-39",
            "defer settlement runs before return value evaluation",
            vmDetail(r));
  }
  {  // V-40 break 结算循环体块的 defer：第 1 轮正常块尾 +1，第 2 轮
     //   break 时再 +1，然后才跳循环尾
    VmResult r;
    runSrc(u"let ran = 0; let i = 0;"
           u"while i < 5 { defer ran = ran + 1; i = i + 1;"
           u"  if i == 2 { break; } }"
           u"return ran;",
           r);
    if (healthy(r, "V-40"))
      check(r.retInt == 2, "V-40", "break settles body defers before jump",
            vmDetail(r));
  }
}

// V-41：方案 C 的 HandleDeref 默认行为（兼容性守卫）。
// 默认实现必须把 Handle 原样返回；derefRValue 对非 Handle 不改动、不报错。
static void runReadValueCases() {
  using namespace Stope::BasicVM;
  Allocator alloc;
  State state;
  state.alloc = &alloc;
  API api;

  Value h;
  h.type = Value::Type::Handle;
  h.data.handle = 0x1234;
  Value out;
  api.HandleDeref(state, h, out);
  check(out.type == Value::Type::Handle && out.data.handle == 0x1234,
        "V-41", "default HandleDeref returns handle unchanged", "out was changed");

  Value integer;
  integer.type = Value::Type::Integer;
  integer.data.integer = 7;
  API::derefRValue(api, state, integer);
  check(integer.type == Value::Type::Integer && integer.data.integer == 7 &&
            !state.HasError(),
        "V-41", "derefRValue leaves non-handle untouched", "non-handle changed");
}

// V-42：opLoad 的非破坏读取（OQ-14 核心）。Identifier 读槽、Handle 走
// HandleDeref，两种情况下 ref 都必须原样留在栈上（这正是纯展开做不到的）。
static void runLoadCases() {
  using namespace Stope::BasicVM;
  Allocator alloc;
  State state;
  state.alloc = &alloc;
  API api;

  // Identifier ref：读 variables[idx]，ref 保留。
  state.variables.resize(2);
  state.variables[1].type = Value::Type::Integer;
  state.variables[1].data.integer = 41;
  state.stack.clear();
  Value ref;
  ref.type = Value::Type::Identifier;
  ref.data.index = 1;
  state.stack.emplace_back();
  state.stack.back() = std::move(ref);
  API::opLoad(api, state);
  check(state.stack.size() == 2 && !state.HasError(), "V-42",
        "Load identifier: stack [ref, value]",
        "size=" + std::to_string(state.stack.size()));
  if (state.stack.size() == 2) {
    check(state.stack[0].type == Value::Type::Identifier &&
              state.stack[0].data.index == 1,
          "V-42", "Load keeps identifier ref intact", "ref replaced");
    check(state.stack[1].type == Value::Type::Integer &&
              state.stack[1].data.integer == 41,
          "V-42", "Load reads variable slot value", "wrong value");
  }

  // Handle ref：默认 HandleDeref 原样返回，ref 与读出的值都在栈上。
  state.errors.clear();
  state.stack.clear();
  Value h;
  h.type = Value::Type::Handle;
  h.data.handle = 0x5678;
  state.stack.emplace_back();
  state.stack.back() = std::move(h);
  API::opLoad(api, state);
  check(state.stack.size() == 2 && !state.HasError(), "V-42",
        "Load handle: stack [ref, value]",
        "size=" + std::to_string(state.stack.size()));
  if (state.stack.size() == 2) {
    check(state.stack[0].type == Value::Type::Handle &&
              state.stack[0].data.handle == 0x5678,
          "V-42", "Load keeps handle ref intact", "handle replaced");
  }

  // 非引用：干净报错，栈不动。
  state.errors.clear();
  state.stack.clear();
  Value bad;
  bad.type = Value::Type::Integer;
  bad.data.integer = 9;
  state.stack.emplace_back();
  state.stack.back() = std::move(bad);
  API::opLoad(api, state);
  check(state.HasError() && state.stack.size() == 1, "V-42",
        "Load rejects non-reference, stack unchanged",
        "size=" + std::to_string(state.stack.size()));
  state.Clear();
}

// ==================== V-43… 循环清理与 for-in 端到端（OQ-13）====================
// 用一个极小的宿主迭代器提供五个 __iter:* 函数：数据固定在静态数组里，
// delete / next 的次数写回同名导出变量，便于断言三种出口都清理到位。
static const int64_t kIterItems[] = {10, 20, 30};
static int g_iterCursor = 0;
static int g_iterNexts = 0;
static int g_iterDeletes = 0;

static int exportSlot(BasicVM::State& s, const std::u16string& name) {
  auto it = s.program->exports.find(name);
  return it == s.program->exports.end() ? -1 : it->second;
}

static void setHostFn(BasicVM::State& s, const std::u16string& name,
                      BasicVM::HostFunction fn) {
  int idx = exportSlot(s, name);
  if (idx < 0)
    return;
  auto& v = s.variables[idx];
  v.type = BasicVM::Value::Type::HostFunction;
  v.data.hostFuncPtr = fn;
}

static void iterCreate(BasicVM::State&, std::span<const BasicVM::Value>,
                       BasicVM::Value& out) {
  g_iterCursor = 0;
  g_iterNexts = 0;
  g_iterDeletes = 0;
  out.type = BasicVM::Value::Type::Integer;
  out.data.integer = 0;  // 句柄：这里就是游标
}
static void iterAtEnd(BasicVM::State&, std::span<const BasicVM::Value>,
                      BasicVM::Value& out) {
  out.type = BasicVM::Value::Type::Integer;
  out.data.integer = g_iterCursor >= 3 ? 1 : 0;
}
static void iterValue(BasicVM::State&, std::span<const BasicVM::Value>,
                      BasicVM::Value& out) {
  out.type = BasicVM::Value::Type::Integer;
  out.data.integer = kIterItems[g_iterCursor];
}
static void iterNext(BasicVM::State& s, std::span<const BasicVM::Value>,
                     BasicVM::Value& out) {
  ++g_iterCursor;
  ++g_iterNexts;
  int idx = exportSlot(s, u"nexts");
  if (idx >= 0)
    s.variables[idx].data.integer = g_iterNexts;
  out.type = BasicVM::Value::Type::Null;
  out.data.data = 0;
}
static void iterDelete(BasicVM::State& s, std::span<const BasicVM::Value>,
                       BasicVM::Value& out) {
  ++g_iterDeletes;
  int idx = exportSlot(s, u"deleted");
  if (idx >= 0)
    s.variables[idx].data.integer = g_iterDeletes;
  out.type = BasicVM::Value::Type::Null;
  out.data.data = 0;
}

static void setupIterHosts(BasicVM::State& s) {
  setHostFn(s, u"__iter:create", iterCreate);
  setHostFn(s, u"__iter:at_end", iterAtEnd);
  setHostFn(s, u"__iter:value", iterValue);
  setHostFn(s, u"__iter:next", iterNext);
  setHostFn(s, u"__iter:delete", iterDelete);
  for (auto name : {u"deleted", u"nexts"}) {
    int idx = exportSlot(s, std::u16string(name));
    if (idx >= 0) {
      s.variables[idx].type = BasicVM::Value::Type::Integer;
      s.variables[idx].data.integer = 0;
    }
  }
}

static void runForVmTests() {
  section("V-43… for 循环与退出清理");
  auto retIntAt = [](const VmResult& r, size_t i) -> int64_t {
    return i < r.returns.size() &&
                   r.returns[i].type == BasicVM::Value::Type::Integer
               ? r.returns[i].data.integer
               : -1;
  };

  {  // V-43 正常跑完：三轮 value + 三次 next + 一次 delete
    VmResult r;
    runSrc(u"export deleted; export nexts; let sum = 0; "
           u"for x in xs { sum += x; } return sum, deleted, nexts;",
           r, setupIterHosts);
    if (healthy(r, "V-43")) {
      check(retIntAt(r, 0) == 60, "V-43", "sum == 60", vmDetail(r));
      check(retIntAt(r, 1) == 1, "V-43", "delete once", vmDetail(r));
      check(retIntAt(r, 2) == 3, "V-43", "next three times", vmDetail(r));
    }
  }
  {  // V-44 break：跳到 loopEnd，delete 仍执行一次
    VmResult r;
    runSrc(u"export deleted; export nexts; let sum = 0; "
           u"for x in xs { sum += x; if x == 20 { break; } } "
           u"return sum, deleted, nexts;",
           r, setupIterHosts);
    if (healthy(r, "V-44")) {
      check(retIntAt(r, 0) == 30, "V-44", "sum == 30", vmDetail(r));
      check(retIntAt(r, 1) == 1, "V-44", "break still deletes", vmDetail(r));
      check(retIntAt(r, 2) == 1, "V-44", "next called once", vmDetail(r));
    }
  }
  {  // V-45 continue：跳到 next，delete 仍在正常结束时执行
    VmResult r;
    runSrc(u"export deleted; export nexts; let sum = 0; "
           u"for x in xs { if x == 20 { continue; } sum += x; } "
           u"return sum, deleted, nexts;",
           r, setupIterHosts);
    if (healthy(r, "V-45")) {
      check(retIntAt(r, 0) == 40, "V-45", "sum == 40", vmDetail(r));
      check(retIntAt(r, 1) == 1, "V-45", "delete once", vmDetail(r));
      check(retIntAt(r, 2) == 3, "V-45", "continue still advances", vmDetail(r));
    }
  }
  {  // V-46 return：结算链内补 delete，且 delete 先于返回值求值
    VmResult r;
    runSrc(u"export deleted; export nexts; "
           u"for x in xs { return x, deleted; }",
           r, setupIterHosts);
    if (healthy(r, "V-46")) {
      check(retIntAt(r, 0) == 10, "V-46", "return x == 10", vmDetail(r));
      check(retIntAt(r, 1) == 1, "V-46", "return sees deleted == 1", vmDetail(r));
    }
  }
  {  // V-47 三段式 continue 必须先走 step；n>10 的 break 防止缺陷时死循环
    VmResult r;
    runSrc(u"let s = 0; let n = 0; "
           u"for let i = 0; i < 3; i += 1 { "
           u"n += 1; if n > 10 { break; } if i == 1 { continue; } s += i; } "
           u"return s, n;",
           r);
    if (healthy(r, "V-47")) {
      check(retIntAt(r, 0) == 2, "V-47", "s == 2 (i=1 skipped)", vmDetail(r));
      check(retIntAt(r, 1) == 3, "V-47", "three iterations", vmDetail(r));
    }
  }
}

void runVmTests() {
  runReturnCases();
  runAtCases();
  runBinaryAndAssign();
  runControlFlow();
  runNoIdentifierLeft();
  runStepCases();
  runDeferCases();
  runReadValueCases();
  runLoadCases();
  runForVmTests();
}

}  // namespace Test
}  // namespace Stope

int main() {
  using namespace Stope::Test;
#ifdef _WIN32
  SetConsoleOutputCP(CP_UTF8);
#endif
  setvbuf(stdout, nullptr, _IONBF, 0);

  printf("=== stope vm tests ===\n");
  runVmTests();

  printf("\n== 汇总\n");
  printf("   断言总数 %d | 失败 %d\n", g_total, g_failed);
  if (g_failed > 0) {
    printf("RESULT: FAILED\n");
    return 1;
  }
  printf("RESULT: PASSED\n");
  return 0;
}
