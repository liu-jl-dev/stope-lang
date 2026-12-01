"""编译器：``golden.txt`` 的 ``CMP`` / ``OUT`` / ``CERRS`` 三个字段（229 条）。

``golden.txt`` 被语法组与编译器组共用：:func:`test_parser.run_case` 一次跑完
词法 → 语法 → 编译，两边各取自己那几个字段。229 条 × 3 个字段 = 687 条断言。
"""

from stope.ast import Prog
from stope.common import Result
from stope.compiler import Compiler, MemberAccessConfig
from stope.lexer import Lexer
from stope.parser import Parser
from stope.program import Program

from . import golden
from .test_parser import CFG, run_case


def run(rep) -> None:
    cases = golden.read_golden("golden.txt")
    if not cases:
        rep.add_fail("编译器", "golden.txt 一条都没读到")
        return
    for rec in cases:
        cid = rec.get("ID", "")
        got = run_case(rec)
        # PRE：预导出名单，逗号分隔（空元素表示一个空名字）；字段为空 = 不预导出
        pre = rec.get("PRE", "")
        pre_exports = pre.split(",") if pre else ()
        prog = Program()
        c = Compiler(CFG)
        rc = c.compile(got["tree"], prog, pre_exports)
        rep.check(cid, "CMP", rec.get("CMP", ""), "OK" if rc == Result.Success else "ERR")
        rep.check(cid, "OUT", rec.get("OUT", ""), golden.dump_program(prog, CFG))
        rep.check(cid, "CERRS", rec.get("CERRS", ""), golden.join_esc(c.errors))
    _check_member_sugar(rep)


def _member_out(src: str, member_cfg=None) -> str:
    tree = Prog()
    Parser(Lexer(src), CFG).parse_program(tree)
    out = Program()
    c = Compiler(CFG, member_cfg)
    assert c.compile(tree, out) == Result.Success, c.errors
    return golden.dump_program(out, CFG)


# `.` 取成员语法糖的本地断言。Prefix 模式是编译设置，不进共享 golden
# （golden 只覆盖默认 Subscript 的 F-19..F-23）。用 dump_program 单行串
# 逐字节比对：语法糖产物必须和手写等价形式完全相同。
def _check_member_sugar(rep) -> None:
    sub = _member_out("a.m;")
    rep.check("M-SUB", "F-19 OUT",
              "code[PushValue(0) PushString(0) At(1) Pop] vars=1 stack=2 maxRet=0 "
              "ints=[] floats=[] strs=[m] binarrs=[] exports=[a:0]", sub)
    rep.check("M-SUB", 'a.m == a["m"]', sub, _member_out('a["m"];'))
    rep.check("M-SUB", 'a.b.c == a["b"]["c"]',
              _member_out("a.b.c;"), _member_out('a["b"]["c"];'))
    rep.check("M-SUB", 'a.m = 1 == a["m"] = 1',
              _member_out("a.m = 1;"), _member_out('a["m"] = 1;'))
    rep.check("M-SUB", 'a.b:c == a["b:c"]',
              _member_out("a.b:c;"), _member_out('a["b:c"];'))

    pre = MemberAccessConfig()
    pre.mode = MemberAccessConfig.Mode.Prefix
    rep.check("M-PREFIX", "a.m == __obj:at:m[a]",
              _member_out("a.m;", pre), _member_out("__obj:at:m[a];", pre))
    rep.check("M-PREFIX", "a.b.c == __obj:at:c[__obj:at:b[a]]",
              _member_out("a.b.c;", pre), _member_out("__obj:at:c[__obj:at:b[a]];", pre))
    my = MemberAccessConfig()
    my.mode = MemberAccessConfig.Mode.Prefix
    my.prefix = "my:at:"
    rep.check("M-PREFIX", "自定义前缀 my:at:",
              _member_out("a.m;", my), _member_out("my:at:m[a];", my))
