// Demo 07: `.` 取成员的两种语法糖 —— 只编译 + 反汇编，不运行。
//
// Stope 本身没有对象模型：`.` 只是编译期的名字改写（OQ-11）。同一句 `a.name`
// 按编译设置产出两种字节码，运行时怎么解释 `__obj:at:name` 这个标识符是宿主
// 的事——编译器不校验、不报错。本 demo 不接执行器，只把两种产物打出来对照。
//
//   默认（Subscript）：a.name  →  a["name"]        → At(a, "name")
//   可选（Prefix）   ：a.name  →  __obj:at:name[a] → At(__obj:at:name, a)
//
// 注意两种产物的 container / key 是**反的**：默认模式容器是 a、键是字符串；
// 前缀模式容器是导出标识符 __obj:at:name、键是 a。这正是必须让 Compiler
// （而不是 Parser）做降级的原因——Parser 产出的 MemberExpr 是中性的。
//
// 前缀由编译设置提供，默认 `__obj:at:`（含尾部冒号）；宿主可用自己的前缀。
// 两种模式与对象模型无关：不传对象模型配置也能编译，只是前缀模式产出的
// 标识符需要宿主自己去绑定（demo05/06 演示了一种绑定方式）。

#ifdef _WIN32
#include <Windows.h>
#endif
#include <iostream>
#include <string>

#include <stope/core.hpp>
#include <stope/debug.hpp>
#include <stope/utf.hpp>

using namespace std;
using namespace Stope;

// 编译 + 反汇编，不运行。返回是否成功。
static bool compileAndDump(const char* title,
                           const u16string& src,
                           const MemberAccessConfig& cfg) {
  if (title != nullptr && title[0] != '\0')
    cout << title << "\n";
  Lexer lexer(src);
  Parser parser(lexer);
  AST::Prog tree;
  parser.ParseProgram(tree);
  for (const auto& e : parser.errors)
    cout << "  parser: " << e << "\n";

  Compiler compiler(nullptr, cfg);
  Program program;
  Result r = compiler.Compile(tree, program);
  for (const auto& e : compiler.errors)
    cout << "  compiler: " << e << "\n";
  if (r != Result::Success || !parser.errors.empty())
    return false;
  cout << DisasmNoCustom(program);
  return true;
}

int main() {
#ifdef _WIN32
  SetConsoleOutputCP(CP_UTF8);
#endif

  // 同一份源码，两种编译设置。
  const u16string src = uR"(
    a.name;
    a.name = 1;
    a.friend.name;
  )";
  cout << "源码：\n"
       << "    a.name;\n"
       << "    a.name = 1;\n"
       << "    a.friend.name;\n";

  // ---------- 1. 默认模式：降级成 ["m"] ----------
  cout << "\n========== 1. 默认 Subscript：a.name → a[\"name\"] ==========\n";
  MemberAccessConfig subscript;  // mode 默认 Subscript
  if (!compileAndDump("", src, subscript))
    return 1;

  // ---------- 2. 前缀模式：降级成 __obj:at:name[a] ----------
  cout << "\n========== 2. Prefix：a.name → __obj:at:name[a] ==========\n";
  MemberAccessConfig prefix;
  prefix.mode = MemberAccessConfig::Mode::Prefix;  // prefix 默认 __obj:at:
  if (!compileAndDump("", src, prefix))
    return 1;

  // ---------- 3. 手写等价形式：产物逐字节相同 ----------
  // 前缀是编译设置提供的：换个前缀，手写形式也要跟着换。
  cout << "\n========== 3. 手写形式对照（产物应与上面逐字节相同） ==========\n";
  const u16string writtenSub = u"a[\"name\"];\na[\"name\"] = 1;\na[\"friend\"][\"name\"];";
  if (!compileAndDump("-- a[\"name\"] 等 --", writtenSub, subscript))
    return 1;
  const u16string writtenPre =
      u"__obj:at:name[a];\n__obj:at:name[a] = 1;\n__obj:at:name[__obj:at:friend[a]];";
  if (!compileAndDump("-- __obj:at:name[a] 等 --", writtenPre, prefix))
    return 1;

  // ---------- 4. 自定义前缀 ----------
  cout << "\n========== 4. 自定义前缀 my:at: ==========\n";
  MemberAccessConfig custom;
  custom.mode = MemberAccessConfig::Mode::Prefix;
  custom.prefix = u"my:at:";
  compileAndDump("", u"a.name;", custom);

  cout << "\n说明：本 demo 只产出字节码，不启动 VM。前缀模式产出的 __obj:at:name\n"
       << "      是导出标识符，需宿主自行绑定；参见 demo05 / demo06 的对象模型。\n";
  return 0;
}
