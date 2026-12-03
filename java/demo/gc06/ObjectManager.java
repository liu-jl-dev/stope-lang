package demo.gc06;

import demo.gc06.Model.Class;
import demo.gc06.Model.CtorDesc;
import demo.gc06.Model.MemberDesc;
import demo.gc06.Model.MemberRef;
import demo.gc06.Model.Method;
import demo.gc06.Model.Obj;
import stope.BasicVM.State;
import stope.BasicVM.Value;

/** obj:* 域的全部行为与 GC 工厂（对应 C++ 的 ObjectManager.*）。
 *
 * 描述符也是 GC 节点：每次 Bind 新建、不去重；方法返回后无人引用即成垃圾，
 * 下次 Collect 收走。demo5 的 bindCache / 手动驱逐在这里全部消失。 */
public final class ObjectManager {
    public final Runtime runtime;
    public final ObjectAllocator alloc = new ObjectAllocator();

    public ObjectManager(Runtime runtime) { this.runtime = runtime; }

    /** 业务对象：classId + 字段槽位。返回 Null = 顶到 maxNodes。 */
    public Value newObject(int clsId) {
        Obj obj = alloc.newObject();
        if (obj == null) return Value.NULL;
        obj.classId = clsId;
        obj.fields = new Value[runtime.classes.get(clsId).properties.size()];
        java.util.Arrays.fill(obj.fields, Value.NULL);
        return Value.ofHandle(obj);
    }

    /** 成员描述符：fields = [Integer 成员 id, 绑定对象 Handle/Null]。 */
    public Value newMemberDesc(int memberId) {
        Obj d = alloc.newObject();
        if (d == null) return Value.NULL;
        d.classId = Model.MEMBER_DESC_CLASS;
        d.fields = new Value[2];
        d.fields[0] = Value.ofInt(memberId);
        d.fields[1] = Value.NULL;
        return Value.ofHandle(d);
    }

    public Value newCtorDesc(int clsId, int ctorId) {
        Obj d = alloc.newObject();
        if (d == null) return Value.NULL;
        d.classId = Model.CTOR_DESC_CLASS;
        d.fields = new Value[2];
        d.fields[0] = Value.ofInt(clsId);
        d.fields[1] = Value.ofInt(ctorId);
        return Value.ofHandle(d);
    }

    /** 绑定描述符：fields = [成员 id, 对象 Handle]；对象引用经 setField 挂上。 */
    public Value bind(int memberId, Value obj) {
        Obj d = alloc.newObject();
        if (d == null) return Value.NULL;
        d.classId = Model.MEMBER_DESC_CLASS;
        d.fields = new Value[2];
        d.fields[0] = Value.ofInt(memberId);
        d.fields[1] = Value.NULL;
        alloc.setField(d, 1, obj);
        return Value.ofHandle(d);
    }

    /** 从成员描述符取成员 id 再绑定；不去重。 */
    public Value bind(Value memberDesc, Value obj) {
        Obj desc = ObjectAllocator.objOf(memberDesc);
        if (desc == null || desc.classId != Model.MEMBER_DESC_CLASS) {
            throw new IllegalStateException("Bind: not a member descriptor");
        }
        return bind((int) desc.fields[0].integer, obj);
    }

    /** 三个开口的公共前奏：先同步根集合，再做本次操作。 */
    public void safePoint() { alloc.syncRoots(); }

    /** Handle 作右值：绑定属性描述符 -> 字段值；业务对象/成员描述符/构造器描述符原样返回。
     *  出错时返回 null（错误已记入 State），调用方不得改写栈槽。 */
    public Value readValue(State s, Value handle) {
        safePoint();
        Obj d = ObjectAllocator.objOf(handle);
        if (d == null || d.classId != Model.MEMBER_DESC_CLASS
                || d.fields.length < 2 || d.fields[1].type != Value.Type.Handle) {
            return handle;
        }
        Obj obj = ObjectAllocator.objOf(d.fields[1]);
        if (obj == null) return handle;
        Class cls = runtime.classes.get(obj.classId);
        MemberRef ref = cls.memberById.get((int) d.fields[0].integer);
        if (ref == null || ref.kind != Model.PROP) {
            s.addError("not a readable property. ");
            return null;
        }
        return obj.fields[ref.index];
    }

    /** obj:<名>[p] -> 绑定成员描述符。 */
    public Value at(State s, Value handle, Value key) {
        safePoint();
        Obj desc = ObjectAllocator.objOf(handle);
        if (desc == null || desc.classId != Model.MEMBER_DESC_CLASS) {
            s.addError("not a member. ");
            return null;
        }
        if (key.type != Value.Type.Handle || ObjectAllocator.objOf(key) == null) {
            s.addError("not an object. ");
            return null;
        }
        Value out = bind(handle, key);
        if (out.type != Value.Type.Handle) {
            s.addError("too many gc nodes. ");
            return null;
        }
        return out;
    }

    /** obj:<属性>[p] = v -> 写字段（两层整数查询：classId 选类，成员 id 查表）。 */
    public void assign(State s, Value handle, Value value) {
        safePoint();
        Obj desc = ObjectAllocator.objOf(handle);
        if (desc == null || desc.classId != Model.MEMBER_DESC_CLASS
                || desc.fields[1].type != Value.Type.Handle) {
            s.addError("not assignable. ");
            return;
        }
        Obj obj = ObjectAllocator.objOf(desc.fields[1]);
        if (obj == null) {
            s.addError("not assignable. ");
            return;
        }
        Class cls = runtime.classes.get(obj.classId); // 第一层：classId 选类
        MemberRef ref = cls.memberById.get((int) desc.fields[0].integer);
        if (ref == null || ref.kind != Model.PROP) {
            s.addError("not assignable. ");
            return;
        }
        alloc.setField(obj, ref.index, value); // 第二层
    }

    /** obj:<名>[p](...) -> 调方法；<Class>:<New>(...) -> 构造。
     *  方法帧的 out 为 Null 占位（弹帧时回填）；构造器帧返回新对象本身。 */
    public Value call(State s, Value handle, Value[] args) {
        safePoint();
        Obj desc = ObjectAllocator.objOf(handle);
        if (desc == null) {
            s.addError("\"Call\" can only call a function. ");
            return null;
        }
        if (desc.classId == Model.CTOR_DESC_CLASS) {
            int clsId = (int) desc.fields[0].integer;
            int ctorId = (int) desc.fields[1].integer;
            Class cls = runtime.classes.get(clsId);
            Method m = cls.methods.get(ctorId);
            Value objHandle = newObject(cls.id);
            if (objHandle.type != Value.Type.Handle) {
                s.addError("too many gc nodes. ");
                return null;
            }
            runtime.pushMethodFrame(m, ObjectAllocator.objOf(objHandle), args, false);
            return objHandle;
        }
        if (desc.classId == Model.MEMBER_DESC_CLASS) {
            int memberId = (int) desc.fields[0].integer;
            if (desc.fields[1].type != Value.Type.Handle) {
                s.addError("method not bound. ");
                return null;
            }
            Obj obj = ObjectAllocator.objOf(desc.fields[1]);
            if (obj == null) {
                s.addError("method not bound. ");
                return null;
            }
            Class cls = runtime.classes.get(obj.classId); // 第一层：classId 选类
            MemberRef ref = cls.memberById.get(memberId);
            if (ref == null || ref.kind != Model.METHOD) {
                s.addError("no method. ");
                return null;
            }
            runtime.pushMethodFrame(cls.methods.get(ref.index), obj, args, true);
            return Value.NULL; // opCall 把占位 Null 放到调用方栈顶，弹帧时回填
        }
        s.addError("\"Call\" can only call a function. ");
        return null;
    }

    /** GC 回收前回调：<delete> 在这里跑；描述符（classId < 0）静默通过。 */
    public void runDestructor(Obj obj) {
        if (obj.classId < 0) return;
        Class cls = runtime.classes.get(obj.classId);
        if (cls.deconstructorId >= 0) {
            runtime.invokeMethod(cls.methods.get(cls.deconstructorId), obj, new Value[0]);
        }
    }

    public void reportLive() {
        alloc.reportAlive();
        if (alloc.rootSet.isEmpty()) {
            System.out.println("[gc] no roots: everything reachable has been freed");
        } else {
            System.out.println("[gc] roots keep " + alloc.rootSet.size() + " object(s) alive");
        }
    }
}
