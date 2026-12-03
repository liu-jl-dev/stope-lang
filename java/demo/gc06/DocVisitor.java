package demo.gc06;

import java.util.List;
import java.util.Map;

import demo.gc06.Model.Class;
import demo.gc06.Model.Function;
import demo.gc06.Model.MemberRef;
import demo.gc06.Model.Method;
import stope.Ast;
import stope.Compiler;
import stope.Lexer;
import stope.Parser;
import stope.Program;
import stope.Stml.Element;
import stope.BasicVM.Value;

/** STML 文档 -> 类与函数，含编译、槽位预算与 self 链接（对应 C++ 的 DocVisitor.*）。
 *
 * <delete> 只设 deconstructor（不注册 obj:delete 成员）；link 阶段多一步 exportBinds：
 * 方法体里的 <类名>:<构造名> / obj:<名> 是它自己的隐式导出，每个 State 都要各自绑，
 * 描述符由宿主的 exportBinds 列表长期持有并 Pin。 */
public final class DocVisitor {
    public void visitDoc(Element doc, Runtime rt) {
        for (Element e : doc.children) {
            if ("class".equals(e.tag)) visitClass(e, rt);
            else if ("func".equals(e.tag)) visitFunc(e, rt);
        }
        linkSelfCalls(rt);
    }

    private void visitClass(Element e, Runtime rt) {
        Class cls = rt.newClass();
        cls.name = e.attrs.get("name");
        rt.classMap.put(cls.name, cls.id); // 命名后再登记：exportBinds 按类名找构造器
        for (Element c : e.children) {
            if ("property".equals(c.tag)) {
                String name = c.attrs.get("name");
                cls.memberById.put(rt.newMemberId(name),
                                   new MemberRef(Model.PROP, cls.properties.size()));
                cls.properties.add(name);
            } else if ("method".equals(c.tag)) {
                int idx = cls.methods.size();
                visitMethod(c, rt, cls);
                String name = cls.methods.get(cls.methods.size() - 1).name;
                if (!name.isEmpty()) {
                    cls.memberById.put(rt.newMemberId(name), new MemberRef(Model.METHOD, idx));
                }
            } else if ("new".equals(c.tag)) {
                int idx = cls.methods.size();
                cls.constructorMap.put(c.attrs.get("name"), idx);
                visitMethod(c, rt, cls);
            } else if ("delete".equals(c.tag) && cls.deconstructorId == -1) {
                cls.deconstructorId = cls.methods.size();
                visitMethod(c, rt, cls);
                // 没有手动删除入口，也不为 <delete> 分配成员 id。
            }
        }
    }

    private void visitMethod(Element e, Runtime rt, Class cls) {
        Method m = new Method();
        m.name = e.attrs.getOrDefault("name", "");
        if (e.attrs.containsKey("params")) parseParams(e.attrs.get("params"), m.params);
        m.program = compile(e.text, m.params);
        bindHosts(m.program, rt, m.hostBinds);
        for (String p : m.params) {
            Integer slot = m.program.exports.get(p);
            if (slot == null) throw new IllegalStateException("unlinked method param: " + p);
            m.paramSlots.add(slot);
        }
        cls.methods.add(m);
    }

    private void visitFunc(Element e, Runtime rt) {
        Function f = new Function();
        f.name = e.attrs.get("name");
        if (e.attrs.containsKey("params")) parseParams(e.attrs.get("params"), f.params);
        f.program = compile(e.text, f.params);
        bindHosts(f.program, rt, f.hostBinds);
        for (String p : f.params) {
            Integer slot = f.program.exports.get(p);
            if (slot == null) throw new IllegalStateException("unlinked function param: " + p);
            f.paramSlots.add(slot);
        }
        rt.functions.add(f);
        rt.funcMap.put(f.name, rt.functions.size() - 1);
    }

    private static void bindHosts(Program prog, Runtime rt, List<int[]> out) {
        for (Map.Entry<String, Integer> e : rt.hostFuncMap.entrySet()) {
            Integer slot = prog.exports.get(e.getKey());
            if (slot != null) out.add(new int[] { slot, e.getValue() });
        }
    }

    /** 链接 self:<属性> / self:<方法名>，并预算方法体里的描述符导出。
     *  必须在全部类访问完之后跑：方法可以引用文档里后定义的成员。 */
    private void linkSelfCalls(Runtime rt) {
        for (Class cls : rt.classes) {
            for (Method m : cls.methods) {
                for (int f = 0; f < cls.properties.size(); ++f) {
                    Integer slot = m.program.exports.get("self:" + cls.properties.get(f));
                    if (slot != null) m.selfProps.add(new int[] { slot, f });
                }
                for (Map.Entry<String, Integer> e : rt.memberNameMap.entrySet()) {
                    String name = e.getKey();
                    if (name.isEmpty()) continue; // <delete> 无名
                    MemberRef ref = cls.memberById.get(e.getValue());
                    if (ref == null || ref.kind != Model.METHOD) continue;
                    Integer slot = m.program.exports.get("self:" + name);
                    if (slot != null) m.selfMethodBinds.add(new int[] { slot, e.getValue() });
                }
                // 方法体里的 <类名>:<构造名> / obj:<名>：描述符装配期创建并 Pin 住。
                for (Map.Entry<String, Integer> e : m.program.exports.entrySet()) {
                    String exportName = e.getKey();
                    int colon = exportName.indexOf(':');
                    if (colon < 0) continue;
                    String head = exportName.substring(0, colon);
                    String tail = exportName.substring(colon + 1);
                    Value handle = null;
                    if ("obj".equals(head)) {
                        Integer mid = rt.memberNameMap.get(tail);
                        if (mid == null) continue; // 不是任何已注册成员
                        handle = rt.objMgr.newMemberDesc(mid);
                    } else {
                        Integer cid = rt.classMap.get(head);
                        if (cid == null) continue;
                        Integer ctorIdx = rt.classes.get(cid).constructorMap.get(tail);
                        if (ctorIdx == null) continue;
                        handle = rt.objMgr.newCtorDesc(cid, ctorIdx);
                    }
                    rt.objMgr.alloc.pin(ObjectAllocator.objOf(handle));
                    m.exportBinds.add(new Object[] { e.getValue(), handle });
                }
                // self: 前缀的隐式导出必须全部链接成功，否则运行时空槽才炸。
                for (Map.Entry<String, Integer> e : m.program.exports.entrySet()) {
                    if (!e.getKey().startsWith("self:")) continue;
                    int slot = e.getValue();
                    boolean linked = false;
                    for (int[] p : m.selfProps) if (p[0] == slot) linked = true;
                    for (int[] b : m.selfMethodBinds) if (b[0] == slot) linked = true;
                    if (!linked) throw new IllegalStateException("unlinked self member: " + e.getKey());
                }
            }
        }
    }

    /** 编译一份源码；preExports = 形参（self:<属性> 走隐式导出）。 */
    private static Program compile(String src, List<String> preExports) {
        Lexer lx = new Lexer(src);
        Parser ps = new Parser(lx);
        Ast.Prog tree = new Ast.Prog();
        ps.parseProgram(tree);
        if (!lx.errors.isEmpty() || !ps.errors.isEmpty()) {
            for (String er : lx.errors) System.out.println("  lexer: " + er);
            for (String er : ps.errors) System.out.println("  parser: " + er);
            throw new IllegalStateException("parse failed");
        }
        Program prog = new Program();
        Compiler comp = new Compiler(prog, null);
        if (!comp.compile(tree, preExports)) {
            for (String er : comp.errors) System.out.println("  compiler: " + er);
            throw new IllegalStateException("compile failed");
        }
        return prog;
    }

    private static void parseParams(String text, List<String> out) {
        String t = text.trim();
        if (t.isEmpty()) return;
        for (String p : t.split("\\s+")) out.add(p);
    }
}
