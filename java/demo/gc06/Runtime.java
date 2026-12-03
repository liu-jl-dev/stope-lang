package demo.gc06;

import java.util.ArrayList;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;

import demo.gc06.Model.Class;
import demo.gc06.Model.Function;
import demo.gc06.Model.GcNode;
import demo.gc06.Model.Frame;
import demo.gc06.Model.Method;
import demo.gc06.Model.Obj;
import stope.BasicVM.State;
import stope.BasicVM.Value;

/** 静态结构 + 显式帧栈 + 驱动（对应 C++ 的 Runtime.*）。
 *
 * 调用栈从 VM 的隐式递归搬进 frames：方法调用压帧、返回弹帧，调用方停在 Call 的
 * 下一条等回填。安全点根扫描 = 帧栈里的 State + 析构同步旁路的 liveStates。 */
public final class Runtime {
    public final List<Value> hostFuncs = new ArrayList<>();
    public final Map<String, Integer> hostFuncMap = new LinkedHashMap<>();
    public final Map<String, Integer> memberNameMap = new LinkedHashMap<>();
    public final Map<String, Integer> classMap = new LinkedHashMap<>();
    public final List<Function> functions = new ArrayList<>();
    public final Map<String, Integer> funcMap = new LinkedHashMap<>();
    public final List<Class> classes = new ArrayList<>();
    public final ObjectManager objMgr;
    public final HostApi hostApi;
    public final List<Frame> frames = new ArrayList<>();
    public final List<State> liveStates = new ArrayList<>();
    public boolean hadErrors = false;

    public Runtime() {
        objMgr = new ObjectManager(this);
        hostApi = new HostApi(objMgr);
        objMgr.alloc.gatherRoots = this::gatherRoots;
        objMgr.alloc.onFree = objMgr::runDestructor;
    }

    /** 枚举全部在册 State 的 variables/stack/returns；只有 Handle 算根。 */
    private List<GcNode> gatherRoots() {
        List<GcNode> out = new ArrayList<>();
        for (Frame f : frames) scanState(f.state, out);
        for (State s : liveStates) scanState(s, out);
        return out;
    }

    private static void scanState(State s, List<GcNode> out) {
        for (Value v : s.variables) addRoot(v, out);
        for (Value v : s.stack) addRoot(v, out);
        for (Value v : s.returns) addRoot(v, out);
    }

    private static void addRoot(Value v, List<GcNode> out) {
        if (v.type == Value.Type.Handle && v.object instanceof GcNode) {
            out.add((GcNode) v.object);
        }
    }

    public void trackState(State s) { liveStates.add(s); }

    public void untrackState(State s) {
        for (int i = liveStates.size() - 1; i >= 0; --i) {
            if (liveStates.get(i) == s) { liveStates.remove(i); return; }
        }
    }

    public int newMemberId(String name) {
        Integer id = memberNameMap.get(name);
        if (id != null) return id;
        int next = memberNameMap.size();
        memberNameMap.put(name, next);
        return next;
    }

    public Class newClass() {
        Class c = new Class();
        c.id = classes.size();
        classes.add(c);
        return c; // classMap 等命名后再登记
    }

    public Function findFunction(String name) {
        Integer idx = funcMap.get(name);
        return idx == null ? null : functions.get(idx);
    }

    public void addHostFunction(String name, Value fn) {
        hostFuncMap.put(name, hostFuncs.size());
        hostFuncs.add(fn);
    }

    /** 装配入口帧：宿主函数、构造器描述符、obj:* 成员描述符绑进导出槽位。 */
    public void pushEntryFrame(Function entry) {
        State state = new State(entry.program);
        hostApi.install(state);
        entry.initializeState(state, new Value[0]);
        for (int[] hb : entry.hostBinds) state.variables[hb[0]] = hostFuncs.get(hb[1]);
        bindEntry(state, entry);
        frames.add(new Frame(state, null, null, false));
    }

    /** 装配方法 State（pushMethodFrame / invokeMethod 共用）。 */
    private void setupMethodState(Method m, Obj self, Value[] args, State state) {
        hostApi.install(state);
        m.initializeState(state, self, args);
        for (int[] hb : m.hostBinds) state.variables[hb[0]] = hostFuncs.get(hb[1]);
        for (Object[] eb : m.exportBinds) state.variables[(Integer) eb[0]] = (Value) eb[1];
        // self:<方法名> 槽位绑 self 的绑定方法描述符，每次调用新建，用完即垃圾。
        for (int[] mb : m.selfMethodBinds) {
            Value h = objMgr.bind(mb[1], Value.ofHandle(self));
            if (h.type != Value.Type.Handle) {
                state.addError("too many gc nodes. ");
            } else {
                state.variables[mb[0]] = h;
            }
        }
    }

    /** 压入方法帧但不执行；驱动循环自然切到栈顶帧。 */
    public void pushMethodFrame(Method m, Obj self, Value[] args, boolean wantsReturn) {
        State state = new State(m.program);
        setupMethodState(m, self, args, state);
        frames.add(new Frame(state, m, self, wantsReturn));
    }

    /** 至多 maxSteps 条指令；弹帧不消耗步数。false = 帧栈已空。 */
    public boolean runSteps(int maxSteps) {
        while (maxSteps > 0 && !frames.isEmpty()) {
            State s = frames.get(frames.size() - 1).state;
            if (s.i >= s.prog.opcodes.size()) {
                finishTopFrame();
                continue;
            }
            if (!s.step()) {
                finishTopFrame(); // 运行期错误：只中止当前帧，调用方继续
                continue;
            }
            --maxSteps;
        }
        return !frames.isEmpty();
    }

    public void runAll() {
        while (runSteps(Integer.MAX_VALUE)) { /* 空转 */ }
    }

    private void finishTopFrame() {
        Frame f = frames.remove(frames.size() - 1);
        finishFrame(f);
    }

    /** 错误打印、self:<属性> 槽位回写字段、返回值回填调用方栈顶。 */
    private void finishFrame(Frame f) {
        for (String e : f.state.errors) {
            System.out.println("  vm: " + e);
            hadErrors = true;
        }
        if (f.method == null) return; // 入口帧：没有 selfProps / 返回值
        for (int[] p : f.method.selfProps) {
            objMgr.alloc.setField(f.self, p[1], f.state.variables[p[0]]);
        }
        if (f.wantsReturn && !frames.isEmpty() && !f.state.returns.isEmpty()) {
            State caller = frames.get(frames.size() - 1).state;
            caller.stack.set(caller.stack.size() - 1, f.state.returns.get(0));
        }
    }

    /** 同步执行整个方法（<delete> 析构路径）：装配 + Run + 收尾，不让出执行权。 */
    public void invokeMethod(Method m, Obj self, Value[] args) {
        State state = new State(m.program);
        setupMethodState(m, self, args, state);
        trackState(state);
        state.run();
        untrackState(state);
        for (String e : state.errors) {
            System.out.println("  vm: " + e);
            hadErrors = true;
        }
        for (int[] p : m.selfProps) {
            objMgr.alloc.setField(self, p[1], state.variables[p[0]]);
        }
    }

    private void bindEntry(State state, Function entry) {
        for (Class cls : classes) {
            for (Map.Entry<String, Integer> e : cls.constructorMap.entrySet()) {
                bindExport(state, entry, cls.name + ":" + e.getKey(),
                           objMgr.newCtorDesc(cls.id, e.getValue()));
            }
            for (String prop : cls.properties) {
                bindExport(state, entry, "obj:" + prop,
                           objMgr.newMemberDesc(newMemberId(prop)));
            }
            for (Method m : cls.methods) {
                if (m.name.isEmpty() || cls.constructorMap.containsKey(m.name)) continue;
                bindExport(state, entry, "obj:" + m.name,
                           objMgr.newMemberDesc(newMemberId(m.name)));
            }
        }
    }

    /** 描述符总是先创建（未被引用的成为 GC 垃圾），只在导出名命中时写槽位。 */
    private static void bindExport(State state, Function entry, String name, Value handle) {
        Integer slot = entry.program.exports.get(name);
        if (slot != null) state.variables[slot] = handle;
    }
}
