package demo.gc06;

import java.util.ArrayList;
import java.util.Arrays;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;

import stope.BasicVM.State;
import stope.BasicVM.Value;
import stope.Program;

/** demo06 的静态结构与宿主对象模型（对应 cpp/demo/06-gc/ 的 Object.* / Class.* / Function.*）。
 *
 * 与 Python/NodeJS 蓝本不同，这里严格对齐 C++：描述符也是 GC 节点（classId 为负哨兵），
 * Handle 统一指向 GcNode；描述符每次绑定新建，由引用计数 + 标记清除统一管理。 */
public final class Model {
    private Model() {}

    /** 成员描述符（classId = -2）：fields = [Integer 成员 id, 绑定对象 Handle/Null]。 */
    public static final int MEMBER_DESC_CLASS = -2;
    /** 构造器描述符（classId = -3）：fields = [Integer 类 id, Integer 构造器下标]。 */
    public static final int CTOR_DESC_CLASS = -3;
    /** 成员种类：查找表 memberById 的值。 */
    public static final int PROP = 0;   // 属性：Assign 写字段 / ReadValue 读字段
    public static final int METHOD = 1; // 方法：Call 调方法

    /** GC 头：侵入式循环双向链表 + 引用计数 + 标记。 */
    public static class GcNode {
        private static long nextId = 1;
        public final long selfId = nextId++; // 诊断打印用（C++ 打指针）
        public GcNode prev;
        public GcNode next;
        public long refCount = 0; // 字段引用（精确）+ 根引用（安全点同步）
        public int mark = 0;      // 0 未标记 / 1 已标记
        public boolean dead = false; // 已摘链待删：级联与 sweep 重叠时防重复释放
    }

    /** 业务对象与描述符共用一种节点：fields 按下标对齐 Class.properties。 */
    public static class Obj extends GcNode {
        public int classId = -1;
        public Value[] fields = new Value[0];

        public Obj() {}
        public Obj(int classId, int fieldNum) {
            this.classId = classId;
            this.fields = new Value[fieldNum];
            Arrays.fill(fields, Value.NULL);
        }
    }

    /** 成员描述符：每次 Bind 新建，不去重。 */
    public static final class MemberDesc extends Obj {
        public MemberDesc(int memberId) {
            super(MEMBER_DESC_CLASS, 2);
            fields[0] = Value.ofInt(memberId);
        }
    }

    /** 构造器描述符：<Class>:<New>。 */
    public static final class CtorDesc extends Obj {
        public CtorDesc(int clsId, int ctorId) {
            super(CTOR_DESC_CLASS, 2);
            fields[0] = Value.ofInt(clsId);
            fields[1] = Value.ofInt(ctorId);
        }
    }

    /** 类内成员位置：kind 决定 index 落在 properties 还是 methods。 */
    public static final class MemberRef {
        public final int kind;
        public final int index;
        public MemberRef(int kind, int index) { this.kind = kind; this.index = index; }
    }

    /** 方法：预计算的整数索引，运行中不做按名查找。 */
    public static final class Method {
        public String name = "";
        public Program program;
        public final List<String> params = new ArrayList<>();
        public final List<int[]> selfProps = new ArrayList<>();       // {变量槽位, 字段下标}
        public final List<int[]> hostBinds = new ArrayList<>();       // {变量槽位, 宿主函数序号}
        public final List<int[]> selfMethodBinds = new ArrayList<>(); // {变量槽位, 成员 id}
        public final List<Object[]> exportBinds = new ArrayList<>();  // {Integer 槽位, Value 描述符 Handle}
        public final List<Integer> paramSlots = new ArrayList<>();

        /** 进入方法帧：self:<属性> 从字段拷入槽位，形参按序注入。 */
        public void initializeState(State state, Obj self, Value[] args) {
            for (int[] p : selfProps) state.variables[p[0]] = self.fields[p[1]];
            for (int k = 0; k < paramSlots.size() && k < args.length; ++k) {
                state.variables[paramSlots.get(k)] = args[k];
            }
        }
    }

    /** 函数（main）：形参预导出在装配期预算好。 */
    public static final class Function {
        public String name = "";
        public Program program;
        public final List<String> params = new ArrayList<>();
        public final List<int[]> hostBinds = new ArrayList<>(); // {变量槽位, 宿主函数序号}
        public final List<Integer> paramSlots = new ArrayList<>();

        public void initializeState(State state, Value[] args) {
            for (int k = 0; k < paramSlots.size() && k < args.length; ++k) {
                state.variables[paramSlots.get(k)] = args[k];
            }
        }
    }

    /** 类定义。 */
    public static final class Class {
        public int id = -1;
        public String name = "";
        public final List<String> properties = new ArrayList<>();
        public final List<Method> methods = new ArrayList<>();
        public final Map<Integer, MemberRef> memberById = new LinkedHashMap<>();
        public final Map<String, Integer> constructorMap = new LinkedHashMap<>();
        public int deconstructorId = -1;
    }

    /** 一个执行帧：State 加「弹栈时怎么收尾」的元数据。 */
    public static final class Frame {
        public final State state;
        public final Method method;   // null = 入口帧（main）
        public final Obj self;        // 方法帧的 self
        public final boolean wantsReturn; // true = 弹栈时把返回值回填调用方栈顶

        public Frame(State state, Method method, Obj self, boolean wantsReturn) {
            this.state = state;
            this.method = method;
            this.self = self;
            this.wantsReturn = wantsReturn;
        }
    }
}
