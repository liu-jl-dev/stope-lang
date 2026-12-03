"""Demo 07：`.` 取成员的两种语法糖 —— 只编译 + 反汇编，不运行。

对应 cpp/demo/07-member-sugar.cpp、gdscript/demo/demo_07.gd 与 nodejs/demo/07-member-sugar.js。

Stope 本身没有对象模型：`.` 只是编译期的名字改写（OQ-11）。同一句 ``a.name``
按编译设置产出两种字节码，运行时怎么解释 ``__obj:at:name`` 这个标识符是宿主
的事——编译器不校验、不报错。本 demo 不接执行器，只把两种产物打出来对照。

  默认（Subscript）：a.name  →  a["name"]        → At(a, "name")
  可选（Prefix）   ：a.name  →  __obj:at:name[a] → At(__obj:at:name, a)

注意两种产物的 container / key 是**反的**：默认模式容器是 a、键是字符串；
前缀模式容器是导出标识符 __obj:at:name、键是 a。这正是必须让 Compiler
（而不是 Parser）做降级的原因——Parser 产出的 MemberExpr 是中性的。

前缀由编译设置提供，默认 ``__obj:at:``（含尾部冒号）；宿主可用自己的前缀。
Python 侧配置入口：``MemberAccessConfig`` / ``MemberAccessMode``，设 mode / prefix，
再作为第二参传给 ``Compiler(custom=None, member_access=cfg)``。

运行：py python/demo/07-member-sugar.py
"""

import os
import sys

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))

from stope import (AST, Compiler, Lexer, MemberAccessConfig,  # noqa: E402
                   MemberAccessMode, Parser, Program, Result,
                   disasm_no_custom)

sys.stdout.reconfigure(encoding="utf-8")

SRC = """
a.name;
a.name = 1;
a.friend.name;
"""

WRITTEN_SUB = """a["name"];
a["name"] = 1;
a["friend"]["name"];"""

WRITTEN_PREFIX = """__obj:at:name[a];
__obj:at:name[a] = 1;
__obj:at:name[__obj:at:friend[a]];"""


def compile_and_dump(title, src, member_access):
    """编译 + 反汇编，不运行。返回是否成功。

    每次都新建 Compiler：配置在构造时拷进 Compiler，事后再改 cfg 无效。
    """
    if title:
        print(title)
    lexer = Lexer(src)
    parser = Parser(lexer)
    tree = AST.Prog()
    parser.parse_program(tree)
    for e in lexer.errors:
        print("  lexer: " + e)
    for e in parser.errors:
        print("  parser: " + e)

    compiler = Compiler(custom=None, member_access=member_access)
    program = Program()
    rc = compiler.compile(tree, program)
    for e in compiler.errors:
        print("  compiler: " + e)
    if rc != Result.Success or lexer.errors or parser.errors:
        return False
    print(disasm_no_custom(program))
    return True


def main():
    print("源码：")
    print("    a.name;")
    print("    a.name = 1;")
    print("    a.friend.name;")

    # ---------- 1. 默认模式：降级成 ["m"] ----------
    print('\n========== 1. 默认 Subscript：a.name → a["name"] ==========')
    subscript = MemberAccessConfig()
    if not compile_and_dump("", SRC, subscript):
        return 1

    # ---------- 2. 前缀模式：降级成 __obj:at:name[a] ----------
    print('\n========== 2. Prefix：a.name → __obj:at:name[a] ==========')
    prefix = MemberAccessConfig()
    prefix.mode = MemberAccessMode.Prefix  # prefix 默认 __obj:at:
    if not compile_and_dump("", SRC, prefix):
        return 1

    # ---------- 3. 手写等价形式：产物逐字节相同 ----------
    # 前缀是编译设置提供的：换个前缀，手写形式也要跟着换。
    print('\n========== 3. 手写形式对照（产物应与上面逐字节相同） ==========')
    if not compile_and_dump('-- a["name"] 等 --', WRITTEN_SUB, subscript):
        return 1
    if not compile_and_dump('-- __obj:at:name[a] 等 --', WRITTEN_PREFIX, prefix):
        return 1

    # ---------- 4. 自定义前缀 ----------
    print('\n========== 4. 自定义前缀 my:at: ==========')
    custom = MemberAccessConfig()
    custom.mode = MemberAccessMode.Prefix
    custom.prefix = "my:at:"
    compile_and_dump("", "a.name;", custom)

    print("\n说明：本 demo 只产出字节码，不启动 VM。前缀模式产出的 __obj:at:name")
    print("      是导出标识符，需宿主自行绑定；参见 demo05 / demo06 的对象模型。")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
