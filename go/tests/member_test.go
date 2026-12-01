package tests

import (
	"testing"

	"stope"
)

// `.` 取成员的本地断言（不进共享 golden）。
// 默认 Subscript 产物须与手写 `["m"]` 逐字节一致；Prefix 产物须与
// 手写 `__obj:at:m[a]` 逐字节一致。

func compileMember(t *testing.T, src string, ma ...stope.MemberAccessConfig) (string, *stope.Prog) {
	t.Helper()
	lx := stope.NewLexer(src)
	ps := stope.NewParser(lx, CFG)
	tree := &stope.Prog{}
	ps.ParseProgram(tree)
	if len(ps.Errors) != 0 {
		t.Fatalf("%s 语法错误: %v", src, ps.Errors)
	}
	prog := stope.NewProgram()
	c := stope.NewCompiler(CFG, ma...)
	rc := c.Compile(tree, prog, nil)
	if rc != stope.RSuccess {
		t.Fatalf("%s 编译错误: %v", src, c.Errors)
	}
	return stope.DumpProgram(prog, CFG), tree
}

func prefixMemberConfig() stope.MemberAccessConfig {
	return stope.MemberAccessConfig{Mode: stope.MemberPrefix, Prefix: "__obj:at:"}
}

func TestMemberSubscriptMatchesAt(t *testing.T) {
	rep := NewReport(t)
	got, _ := compileMember(t, "a.m;")
	want, _ := compileMember(t, "a[\"m\"];")
	rep.Check("M-01", "a.m ≡ a[\"m\"]", want, got)

	got, _ = compileMember(t, "a.m = 1;")
	want, _ = compileMember(t, "a[\"m\"] = 1;")
	rep.Check("M-02", "a.m = 1 ≡ a[\"m\"] = 1", want, got)
	t.Logf("Subscript 本地断言 %d 条，失败 %d 条", rep.Passed, rep.Failed)
}

func TestMemberPrefixMatchesIdentAt(t *testing.T) {
	rep := NewReport(t)
	cfg := prefixMemberConfig()
	got, _ := compileMember(t, "a.m;", cfg)
	want, _ := compileMember(t, "__obj:at:m[a];")
	rep.Check("M-03", "Prefix a.m ≡ __obj:at:m[a]", want, got)

	got, _ = compileMember(t, "a.m = 1;", cfg)
	want, _ = compileMember(t, "__obj:at:m[a] = 1;")
	rep.Check("M-04", "Prefix a.m = 1 ≡ __obj:at:m[a] = 1", want, got)
	t.Logf("Prefix 本地断言 %d 条，失败 %d 条", rep.Passed, rep.Failed)
}

func TestMemberShape(t *testing.T) {
	rep := NewReport(t)
	cases := []struct{ cid, src, want string }{
		{"M-05", "a.m;", "ExprStmt(Member(Ident(a); m))"},
		{"M-06", "a.b.c;", "ExprStmt(Member(Member(Ident(a); b); c))"},
		{"M-07", "a:b.c;", "ExprStmt(Member(Ident(a:b); c))"},
		{"M-08", "a.b:c;", "ExprStmt(Member(Ident(a); b:c))"},
		{"M-09", "a.m = 1;", "Assign(Member(Ident(a); m), Int(1))"},
	}
	for _, c := range cases {
		_, tree := compileMember(t, c.src)
		rep.Check(c.cid, "SHAPE", c.want, stope.ShapeProg(tree))
	}
	t.Logf("SHAPE 本地断言 %d 条，失败 %d 条", rep.Passed, rep.Failed)
}

func TestMemberDoesNotConsumeAST(t *testing.T) {
	rep := NewReport(t)
	lx := stope.NewLexer("defer a.m;")
	ps := stope.NewParser(lx, CFG)
	tree := &stope.Prog{}
	ps.ParseProgram(tree)
	rep.CheckInt("M-10", "语法错误", 0, len(ps.Errors))

	c := stope.NewCompiler(CFG, prefixMemberConfig())
	p1, p2 := stope.NewProgram(), stope.NewProgram()
	if rc := c.Compile(tree, p1, nil); rc != stope.RSuccess {
		t.Fatalf("第一次编译失败: %v", c.Errors)
	}
	if rc := c.Compile(tree, p2, nil); rc != stope.RSuccess {
		t.Fatalf("第二次编译失败: %v", c.Errors)
	}
	rep.Check("M-10", "两次编译产物一致", stope.DumpProgram(p1, CFG), stope.DumpProgram(p2, CFG))
	t.Logf("AST 复用本地断言 %d 条，失败 %d 条", rep.Passed, rep.Failed)
}
