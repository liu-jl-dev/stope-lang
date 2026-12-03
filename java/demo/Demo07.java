package demo;

import stope.*;
import java.util.List;

/** demo 07：`.` 取成员的两种语法糖 —— 只编译 + 反汇编，不运行。
 *
 * Stope 本身没有对象模型：`.` 只是编译期的名字改写（OQ-11）。同一句 `a.name`
 * 按编译设置产出两种字节码，运行时怎么解释 `__obj:at:name` 这个标识符是宿主
 * 的事——编译器不校验、不报错。本 demo 不接执行器，只把两种产物打出来对照。
 *
 *   默认（Subscript）：a.name  →  a["name"]        → At(a, "name")
 *   可选（Prefix）   ：a.name  →  __obj:at:name[a] → At(__obj:at:name, a)
 *
 * 注意两种产物的 container / key 是反的：默认模式容器是 a、键是字符串；
 * 前缀模式容器是导出标识符 __obj:at:name、键是 a。这正是必须让 Compiler
 * （而不是 Parser）做降级的原因——Parser 产出的 MemberExpr 是中性的。
 */
public final class Demo07 {
    private static final String SRC = """
        a.name;
        a.name = 1;
        a.friend.name;
        """;
    private static final String WRITTEN_SUB = """
        a["name"];
        a["name"] = 1;
        a["friend"]["name"];
        """;
    private static final String WRITTEN_PREFIX = """
        __obj:at:name[a];
        __obj:at:name[a] = 1;
        __obj:at:name[__obj:at:friend[a]];
        """;

    /** 编译 + 反汇编，不运行。返回是否成功。 */
    private static boolean compileAndDump(String title, String src, Compiler.MemberAccessConfig cfg) {
        if (title != null && !title.isEmpty()) System.out.println(title);

        Lexer lx = new Lexer(src);
        Parser ps = new Parser(lx);
        Ast.Prog tree = new Ast.Prog();
        ps.parseProgram(tree);
        for (String e : lx.errors) System.out.println("  lexer: " + e);
        for (String e : ps.errors) System.out.println("  parser: " + e);

        Program prog = new Program();
        Compiler comp = new Compiler(prog, null, cfg);
        boolean ok = comp.compile(tree, List.of());
        for (String e : comp.errors) System.out.println("  compiler: " + e);
        if (!ok || !lx.errors.isEmpty() || !ps.errors.isEmpty()) return false;

        System.out.print(Debug.disasm(prog, null));
        return true;
    }

    public static void main(String[] args) {
        // Windows 控制台默认 GBK；重设 stdout 为 UTF-8（对齐 C++ demo 的 SetConsoleOutputCP）。
        System.setOut(new java.io.PrintStream(
            new java.io.FileOutputStream(java.io.FileDescriptor.out), true,
            java.nio.charset.StandardCharsets.UTF_8));

        System.out.println("源码：");
        System.out.println("    a.name;");
        System.out.println("    a.name = 1;");
        System.out.println("    a.friend.name;");

        // ---------- 1. 默认模式：降级成 ["name"] ----------
        System.out.println("\n========== 1. 默认 Subscript：a.name → a[\"name\"] ==========");
        if (!compileAndDump("", SRC, new Compiler.MemberAccessConfig())) System.exit(1);

        // ---------- 2. 前缀模式：降级成 __obj:at:name[a] ----------
        System.out.println("\n========== 2. Prefix：a.name → __obj:at:name[a] ==========");
        Compiler.MemberAccessConfig prefix = new Compiler.MemberAccessConfig();
        prefix.mode = Compiler.MemberAccessConfig.Mode.PREFIX; // prefix 默认 __obj:at:
        if (!compileAndDump("", SRC, prefix)) System.exit(1);

        // ---------- 3. 手写等价形式：产物逐字节相同 ----------
        // 前缀是编译设置提供的：换个前缀，手写形式也要跟着换。
        System.out.println("\n========== 3. 手写形式对照（产物应与上面逐字节相同） ==========");
        if (!compileAndDump("-- a[\"name\"] 等 --", WRITTEN_SUB, new Compiler.MemberAccessConfig())) System.exit(1);
        if (!compileAndDump("-- __obj:at:name[a] 等 --", WRITTEN_PREFIX, prefix)) System.exit(1);

        // ---------- 4. 自定义前缀 ----------
        System.out.println("\n========== 4. 自定义前缀 my:at: ==========");
        Compiler.MemberAccessConfig custom = new Compiler.MemberAccessConfig();
        custom.mode = Compiler.MemberAccessConfig.Mode.PREFIX;
        custom.prefix = "my:at:";
        if (!compileAndDump("", "a.name;", custom)) System.exit(1);

        System.out.println("\n说明：本 demo 只产出字节码，不启动 VM。前缀模式产出的 __obj:at:name");
        System.out.println("      是导出标识符，需宿主自行绑定；对象模型约定见 docs/object-oriented.md。");
    }
}
