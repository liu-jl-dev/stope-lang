using System;
using System.Text;

using Stope;

namespace Stope.Demo;

/// <summary>
/// Demo 07: `.` 取成员的两种语法糖 —— 只编译 + 反汇编，不运行。
/// <para>对应 <c>cpp/demo/07-member-sugar.cpp</c>、<c>gdscript/demo/demo_07.gd</c> 与
/// <c>nodejs/demo/07-member-sugar.js</c>。</para>
/// <para>运行：<c>dotnet run --project csharp/demo/07-member-sugar</c></para>
/// <para>
/// Stope 本身没有对象模型：`.` 只是编译期的名字改写（OQ-11）。同一句 <c>a.name</c>
/// 按编译设置产出两种字节码，运行时怎么解释 <c>__obj:at:name</c> 这个标识符是宿主
/// 的事——编译器不校验、不报错。本 demo 不接执行器，只把两种产物打出来对照。
/// </para>
/// <para>
/// 默认（Subscript）：<c>a.name → a["name"] → At(a, "name")</c>；
/// 可选（Prefix）：<c>a.name → __obj:at:name[a] → At(__obj:at:name, a)</c>。
/// 两种产物的 container / key 是**反的**：默认模式容器是 a、键是字符串；前缀模式
/// 容器是导出标识符 __obj:at:name、键是 a。这正是必须让 Compiler（而不是 Parser）
/// 做降级的原因——Parser 产出的 MemberExpr 是中性的。
/// </para>
/// <para>
/// 前缀由编译设置提供，默认 <c>__obj:at:</c>（含尾部冒号）；宿主可用自己的前缀。
/// C# 侧配置入口：<see cref="MemberAccessConfig"/>，设 <see cref="MemberAccessConfig.Mode"/>
/// / <see cref="MemberAccessConfig.Prefix"/>，再作为第二参传给
/// <c>new Compiler(null, memberAccess)</c>。
/// </para>
/// </summary>
internal static class Demo07
{
    private const string Src = """
        a.name;
        a.name = 1;
        a.friend.name;
        """;

    private const string WrittenSub = """
        a["name"];
        a["name"] = 1;
        a["friend"]["name"];
        """;

    private const string WrittenPrefix = """
        __obj:at:name[a];
        __obj:at:name[a] = 1;
        __obj:at:name[__obj:at:friend[a]];
        """;

    private static int Main()
    {
        Console.OutputEncoding = Encoding.UTF8;

        Console.WriteLine("源码：");
        Console.WriteLine("    a.name;");
        Console.WriteLine("    a.name = 1;");
        Console.WriteLine("    a.friend.name;");

        // ---------- 1. 默认模式：降级成 ["m"] ----------
        Console.WriteLine("\n========== 1. 默认 Subscript：a.name → a[\"name\"] ==========");
        var subscript = new MemberAccessConfig();
        if (!CompileAndDump("", Src, subscript)) return 1;

        // ---------- 2. 前缀模式：降级成 __obj:at:name[a] ----------
        Console.WriteLine("\n========== 2. Prefix：a.name → __obj:at:name[a] ==========");
        var prefix = new MemberAccessConfig();
        prefix.Mode = MemberAccessConfig.MemberAccessMode.Prefix; // Prefix 默认 __obj:at:
        if (!CompileAndDump("", Src, prefix)) return 1;

        // ---------- 3. 手写等价形式：产物逐字节相同 ----------
        // 前缀是编译设置提供的：换个前缀，手写形式也要跟着换。
        Console.WriteLine("\n========== 3. 手写形式对照（产物应与上面逐字节相同） ==========");
        if (!CompileAndDump("-- a[\"name\"] 等 --", WrittenSub, subscript)) return 1;
        if (!CompileAndDump("-- __obj:at:name[a] 等 --", WrittenPrefix, prefix)) return 1;

        // ---------- 4. 自定义前缀 ----------
        Console.WriteLine("\n========== 4. 自定义前缀 my:at: ==========");
        var custom = new MemberAccessConfig();
        custom.Mode = MemberAccessConfig.MemberAccessMode.Prefix;
        custom.Prefix = "my:at:";
        CompileAndDump("", "a.name;", custom);

        Console.WriteLine("\n说明：本 demo 只产出字节码，不启动 VM。前缀模式产出的 __obj:at:name");
        Console.WriteLine("      是导出标识符，需宿主自行绑定；参见 demo05 / demo06 的对象模型。");
        return 0;
    }

    /// <summary>编译 + 反汇编，不运行。返回是否成功。</summary>
    /// <remarks>每次都新建 Compiler：配置在构造时拷进 Compiler，事后再改 cfg 无效。</remarks>
    private static bool CompileAndDump(string title, string src, MemberAccessConfig cfg)
    {
        if (title.Length > 0) Console.WriteLine(title);

        var lexer = new Lexer(src);
        var parser = new Parser(lexer);
        var tree = new Prog();
        parser.ParseProgram(tree);
        foreach (var e in lexer.Errors) Console.WriteLine("  lexer: " + e);
        foreach (var e in parser.Errors) Console.WriteLine("  parser: " + e);

        var compiler = new Compiler(null, cfg);
        var program = new Program();
        var rc = compiler.Compile(tree, program);
        foreach (var e in compiler.Errors) Console.WriteLine("  compiler: " + e);
        if (rc != Result.Success || lexer.Errors.Count > 0 || parser.Errors.Count > 0)
        {
            return false;
        }
        Console.WriteLine(Debug.DisasmNoCustom(program));
        return true;
    }
}
