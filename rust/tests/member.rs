//! `.` 取成员的本地断言（不进共享 golden）。
//!
//! 默认 Subscript 产物必须与手写 `["m"]` 逐字节一致；Prefix 产物必须与
//! 手写 `__obj:at:m[a]` 逐字节一致。

use common::{dump_program, main_cfg};
use stope::{
    ast, Compiler, MemberAccessConfig, MemberAccessMode, Parser, Prog, Program,
    Result as StopeResult,
};

mod common;

fn compile(src: &str, member_access: Option<MemberAccessConfig>) -> String {
    let mut ps = Parser::new(src, Some(main_cfg()));
    let mut tree = Prog::default();
    ps.parse_program(&mut tree);
    assert!(!ps.has_err(), "{} 语法错误: {:?}", src, ps.errors);

    let mut prog = Program::new();
    let mut c = match member_access {
        Some(cfg) => Compiler::new_with_member_access(Some(main_cfg()), cfg),
        None => Compiler::new(Some(main_cfg())),
    };
    let rc = c.compile(&tree, &mut prog, &[]);
    assert!(matches!(rc, StopeResult::Success), "{} 编译错误: {:?}", src, c.errors);
    dump_program(&prog, Some(&main_cfg()))
}

fn shape(src: &str) -> String {
    let mut ps = Parser::new(src, Some(main_cfg()));
    let mut tree = Prog::default();
    ps.parse_program(&mut tree);
    assert!(!ps.has_err(), "{} 语法错误: {:?}", src, ps.errors);
    ast::shape_prog(&tree)
}

#[test]
fn member_subscript_matches_handwritten_at() {
    assert_eq!(compile("a.m;", None), compile("a[\"m\"];", None), "a.m ≡ a[\"m\"]");
    assert_eq!(
        compile("a.m = 1;", None),
        compile("a[\"m\"] = 1;", None),
        "a.m = 1 ≡ a[\"m\"] = 1"
    );
}

#[test]
fn member_prefix_matches_handwritten_ident_at() {
    let cfg = MemberAccessConfig {
        mode: MemberAccessMode::Prefix,
        prefix: "__obj:at:".to_string(),
    };
    assert_eq!(
        compile("a.m;", Some(cfg.clone())),
        compile("__obj:at:m[a];", None),
        "Prefix: a.m ≡ __obj:at:m[a]"
    );
    assert_eq!(
        compile("a.m = 1;", Some(cfg)),
        compile("__obj:at:m[a] = 1;", None),
        "Prefix: a.m = 1 ≡ __obj:at:m[a] = 1"
    );
}

#[test]
fn member_shape_matches_golden() {
    // 与 golden.txt F-19..F-22 逐字一致
    assert_eq!(shape("a.m;"), "ExprStmt(Member(Ident(a); m))");
    assert_eq!(shape("a.b.c;"), "ExprStmt(Member(Member(Ident(a); b); c))");
    assert_eq!(shape("a:b.c;"), "ExprStmt(Member(Ident(a:b); c))");
    assert_eq!(shape("a.b:c;"), "ExprStmt(Member(Ident(a); b:c))");
    assert_eq!(shape("a.m = 1;"), "Assign(Member(Ident(a); m), Int(1))");
}

#[test]
fn member_compile_does_not_consume_ast() {
    // defer 载荷会重编译同一棵树：同一 AST 编译两次的产物必须一致。
    let cfg = MemberAccessConfig {
        mode: MemberAccessMode::Prefix,
        prefix: "__obj:at:".to_string(),
    };
    let mut ps = Parser::new("defer a.m;", Some(main_cfg()));
    let mut tree = Prog::default();
    ps.parse_program(&mut tree);
    assert!(!ps.has_err(), "语法错误: {:?}", ps.errors);
    let mut c = Compiler::new_with_member_access(Some(main_cfg()), cfg);
    let mut p1 = Program::new();
    let mut p2 = Program::new();
    assert!(matches!(c.compile(&tree, &mut p1, &[]), StopeResult::Success));
    assert!(matches!(c.compile(&tree, &mut p2, &[]), StopeResult::Success));
    assert_eq!(dump_program(&p1, Some(&main_cfg())), dump_program(&p2, Some(&main_cfg())));
}
