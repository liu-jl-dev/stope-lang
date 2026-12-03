package demo;

import java.nio.charset.StandardCharsets;

import demo.gc06.DocVisitor;
import demo.gc06.Model.Function;
import demo.gc06.Runtime;
import stope.BasicVM.Value;
import stope.Stml.Element;
import stope.Stml.LexerState;
import stope.StmlLexer;
import stope.StmlParser;

/** demo 06：宿主侧对象模型 + GC（对应 cpp/demo/06-gc.cpp）。
 *
 * 与 C++/Python/NodeJS 的差异：Java 的 BasicVM.State 是 final，没有 API 虚表，所以
 * demo/gc06/HostApi 用 State.customOps 覆写 Assign(0)/Call(10)/At(11)/Return(32)，
 * 并在宿主侧实现 derefRValue（属性 rvalue 读与链式读）。VM 核心 java/stope/ 不改。
 *
 * 运行：bash java/build.sh && java -cp java/out demo.Demo06 */
public final class Demo06 {
    /** DOC 原文（与 C++ 用例逐字一致，含 BlockGuard 与用例 3 的 rvalue/链式读）。 */
    private static final String DOC = """
        <stml>

        <class name="Person">
          <property name="name" />
          <property name="age" />
          <property name="friend" />
          <property name="partner" />
          <method name="Greet">
            println("i am ", self:name, ", ", self:age, " years old.");
          </method>
          <method name="Age">
            return self:age;
          </method>
          <method name="Introduce">
            println("-- introducing --");
            self:Greet();
            println("age via self:Age() = ", self:Age());
          </method>
          <method name="BlockGuard">
            // 块内 let 的 guard 对象：块退出不产生任何指令——槽位归还编译器的
            // 复用池，但值还在 variables 里，gc 根扫描每次都扫得到。
            {
              let f = Person:New("block-guard", 1);
            }
            println("-- block exited: nothing freed, nothing printed --");
          </method>
          <method name="Pair">
            // 循环引用：a、b 互指，且只存在于本方法的变量里。方法一返回，两个
            // 变量槽位随栈帧销毁，引用计数停在 1 互相锁定——计数收不走，只能
            // 等标记清除裁决。
            let a = Person:New("cycle.a", 1);
            let b = Person:New("cycle.b", 2);
            obj:partner[a] = b;
            obj:partner[b] = a;
          </method>
          <new name="New" params="name age">
            self:name = name;
            self:age = age;
          </new>
          <delete>
            // 析构函数：gc 回收对象前自动跑，可以打遗言、清理宿主的非托管资源。
            println("[Person] deleted: ", self:name);
          </delete>
        </class>

        <func name="main">
          let p = Person:New("James", 18);
          obj:Introduce[p]();

          // 1) 引用计数级联：孩子只挂在字段上，覆盖成 null 旧值计数归零，
          //    立即析构（安全点刚同步过根，VM 侧再无 Handle，即时释放是可靠的）。
          obj:friend[p] = Person:New("Jimmy", 1);
          println("-- expect [Person] deleted: Jimmy right above --");
          obj:friend[p] = null;

          // 2) 循环引用：引用计数收不走，脚本侧也没有 gc 函数可调——裁决时机在
          //    宿主手里：驱动循环的帧边界 Collect（见 main），游戏里就是
          //    「每 N 帧收集一次」。
          obj:Pair[p]();
          println("-- expect nothing above: the pair is locked in a cycle --");
          println("-- expect two [Person] deleted above at a frame-boundary collect --");

          // 3) 属性 rvalue 读：obj:<属性>[对象] 在读取语境下由宿主的 derefRValue
          //    解引用成字段值，无需再经 getter 方法；链式 obj:<属性>[obj:<属性>[p]]
          //    的链内描述符也会逐层解引用。
          obj:friend[p] = Person:New("Friendly", 7);
          println("friend name (chained) = ", obj:name[obj:friend[p]]);
          println("own age (rvalue) = ", obj:age[p]);

          // 4) 垃圾 churn：丢弃结果的对象走引用计数路径，在下个安全点被逐个收走；
          //    一路积累的一次性描述符（self 绑定等）由帧边界的标记清除成批收走。
          let i = 0;
          while i < 100 {
            Person:New("garbage", i);
            i = i + 1;
          }
          println("-- expect batches of deleted above: safe-point refcount + frame-boundary sweep --");
        </func>

        </stml>
        """;

    public static void main(String[] args) {
        // Windows 控制台默认 GBK；重设 stdout 为 UTF-8（对齐 C++ demo 的 SetConsoleOutputCP）。
        System.setOut(new java.io.PrintStream(
            new java.io.FileOutputStream(java.io.FileDescriptor.out), true,
            StandardCharsets.UTF_8));

        Runtime runtime = new Runtime();
        runtime.objMgr.alloc.maxNodes = 4096; // gc 节点上限（对象 + 描述符都算）；
        // 顶到上限先 Collect 仍不够则开口报 too many gc nodes.；0 = 不限
        runtime.addHostFunction("println", Value.ofHostFn(null, (ctx, argv) -> {
            StringBuilder out = new StringBuilder();
            for (Value a : argv) {
                switch (a.type) {
                    case Integer -> out.append(a.integer);
                    case Float -> out.append(formatFloat(a.float_));
                    case String -> out.append(a.string);
                    default -> { /* 其它类型忽略，与 C++ demo 一致 */ }
                }
            }
            System.out.println(out);
            return Value.NULL;
        }));
        // 没有 gc:Collect：gc 时机完全归帧循环（下方 slices % 25 == 0）。

        // ---------- 1. STML 解析：代码段标签按 Stope 代码扫 ----------
        StmlLexer lexer = new StmlLexer(DOC);
        StmlParser parser = new StmlParser(lexer);
        Element root = new Element();
        if (!parser.parse(root, tag ->
                ("method".equals(tag) || "new".equals(tag) || "delete".equals(tag)
                 || "func".equals(tag)) ? LexerState.Stope : LexerState.Xml)) {
            for (String e : parser.errors) System.out.println(e);
            System.exit(1);
        }

        // ---------- 2. 访问文档：构建类、编译函数 ----------
        DocVisitor visitor = new DocVisitor();
        Function mainFunc;
        try {
            visitor.visitDoc(root, runtime);
            mainFunc = runtime.findFunction("main");
        } catch (RuntimeException ex) {
            System.out.println(ex.getMessage());
            System.exit(1);
            return;
        }
        if (mainFunc == null) {
            System.out.println("no main function");
            System.exit(1);
            return;
        }

        // ---------- 3. 装配入口帧：绑定归 Runtime.pushEntryFrame ----------
        runtime.pushEntryFrame(mainFunc);

        // ---------- 4. 运行：25 帧 × 20 步 + 帧边界 Collect，再 RunAll ----------
        int slices = 0;
        while (slices < 25 && runtime.runSteps(20)) {
            ++slices;
            if (slices % 25 == 0) {
                runtime.objMgr.alloc.collect();
                System.out.println("[gc] frame slice " + slices + ": collect freed "
                                   + runtime.objMgr.alloc.lastFreed);
            }
        }
        runtime.runAll();
        System.out.println("-- " + slices + " stepped slice(s), 20 steps each, then RunAll --");
        runtime.objMgr.alloc.collect(); // 入口帧弹出后 p 不可达：最后一次收集
        runtime.objMgr.reportLive();    // 帧栈已空，根集合随最后一步同步清零
        if (runtime.hadErrors) System.exit(1);
    }

    /** 浮点按 C++ iostream 默认精度（6 位有效数字）打，读起来对得上。 */
    private static String formatFloat(double v) {
        if (v == (long) v && Math.abs(v) < 1e15) return String.valueOf((long) v);
        return String.format(java.util.Locale.ROOT, "%.6g", v);
    }
}
