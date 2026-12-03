//! Demo 07：`.` 取成员的两种语法糖 —— 只编译 + 反汇编，不运行。
//!
//! Stope 本身没有对象模型：`.` 只是编译期的名字改写（OQ-11）。同一句 `a.name`
//! 按编译设置产出两种字节码，运行时怎么解释 `__obj:at:name` 这个标识符是宿主
//! 的事——编译器不校验、不报错。本 demo 不接执行器，只把两种产物打出来对照。
//!
//!   默认（Subscript）：a.name  →  a["name"]        → At(a, "name")
//!   可选（Prefix）   ：a.name  →  __obj:at:name[a] → At(__obj:at:name, a)
//!
//! 注意两种产物的 container / key 是**反的**：默认模式容器是 a、键是字符串；
//! 前缀模式容器是导出标识符 __obj:at:name、键是 a。这正是必须让 Compiler
//! （而不是 Parser）做降级的原因——Parser 产出的 MemberExpr 是中性的。
//!
//! 前缀由编译设置提供，默认 `__obj:at:`（含尾部冒号）；宿主可用自己的前缀。
//! 两种模式与对象模型无关：不传对象模型配置也能编译，只是前缀模式产出的
//! 标识符需要宿主自己去绑定（demo05/06 演示了一种绑定方式）。
//!
//! 运行：cargo run --bin demo07

use stope::{
    disasm_no_custom, Compiler, MemberAccessConfig, MemberAccessMode, Parser, Prog, Program,
    Result as StopeResult,
};

/// 编译 + 反汇编，不运行。返回是否成功。
fn compile_and_dump(title: &str, src: &str, cfg: MemberAccessConfig) -> bool {
    if !title.is_empty() {
        println!("{}", title);
    }
    let mut parser = Parser::new(src, None);
    let mut tree = Prog::default();
    parser.parse_program(&mut tree);
    for e in parser.lexer().errors.iter().chain(parser.errors.iter()) {
        println!("  parser: {}", e);
    }

    let mut program = Program::new();
    let mut compiler = Compiler::new_with_member_access(None, cfg);
    let r = compiler.compile(&tree, &mut program, &[]);
    for e in &compiler.errors {
        println!("  compiler: {}", e);
    }
    if r != StopeResult::Success || !parser.errors.is_empty() {
        return false;
    }
    print!("{}", disasm_no_custom(&program));
    true
}

fn main() {
    // 同一份源码，两种编译设置。
    const SRC: &str = "
    a.name;
    a.name = 1;
    a.friend.name;
";
    println!("源码：");
    println!("    a.name;");
    println!("    a.name = 1;");
    println!("    a.friend.name;");

    // ---------- 1. 默认模式：降级成 ["name"] ----------
    println!("\n========== 1. 默认 Subscript：a.name → a[\"name\"] ==========");
    let subscript = MemberAccessConfig::default(); // mode 默认 Subscript
    if !compile_and_dump("", SRC, subscript.clone()) {
        std::process::exit(1);
    }

    // ---------- 2. 前缀模式：降级成 __obj:at:name[a] ----------
    println!("\n========== 2. Prefix：a.name → __obj:at:name[a] ==========");
    let prefix = MemberAccessConfig {
        mode: MemberAccessMode::Prefix,
        ..MemberAccessConfig::default()
    }; // prefix 默认 __obj:at:
    if !compile_and_dump("", SRC, prefix.clone()) {
        std::process::exit(1);
    }

    // ---------- 3. 手写等价形式：产物逐字节相同 ----------
    // 前缀是编译设置提供的：换个前缀，手写形式也要跟着换。
    println!("\n========== 3. 手写形式对照（产物应与上面逐字节相同） ==========");
    let written_sub = "a[\"name\"];\na[\"name\"] = 1;\na[\"friend\"][\"name\"];";
    if !compile_and_dump("-- a[\"name\"] 等 --", written_sub, subscript) {
        std::process::exit(1);
    }
    let written_pre =
        "__obj:at:name[a];\n__obj:at:name[a] = 1;\n__obj:at:name[__obj:at:friend[a]];";
    if !compile_and_dump("-- __obj:at:name[a] 等 --", written_pre, prefix) {
        std::process::exit(1);
    }

    // ---------- 4. 自定义前缀 ----------
    println!("\n========== 4. 自定义前缀 my:at: ==========");
    let custom = MemberAccessConfig {
        mode: MemberAccessMode::Prefix,
        prefix: "my:at:".to_string(),
    };
    compile_and_dump("", "a.name;", custom);

    println!(
        "\n说明：本 demo 只产出字节码，不启动 VM。前缀模式产出的 __obj:at:name\n      是导出标识符，需宿主自行绑定；参见 demo05 / demo06 的对象模型。"
    );
}
