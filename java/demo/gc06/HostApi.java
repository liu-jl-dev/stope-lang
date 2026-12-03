package demo.gc06;

import stope.BasicVM.State;
import stope.BasicVM.Value;
import stope.Opcode;

/** 四个开口的宿主实现：覆写 Assign(0) / Call(10) / At(11) / Return(32)。
 *
 * Java 的 State 是 final，readOperand/atTop/storeBinary 都是 private；所以这里用
 * s.prog.opcodes.get(++s.i) 读操作数，自己按栈下标取槽位。step()/run() 执行完 handler
 * 后统一 i++，与内置指令的栈纪律一致。每个新 State 都要 install 一次。 */
public final class HostApi {
    private final ObjectManager mgr;

    public HostApi(ObjectManager mgr) { this.mgr = mgr; }

    public void install(State s) {
        s.customOps.put(Opcode.Assign, this::assign);
        s.customOps.put(Opcode.Call, this::call);
        s.customOps.put(Opcode.At, this::at);
        s.customOps.put(Opcode.Return, this::ret);
    }

    /** 宿主侧 derefRValue：绑定属性描述符解引用成字段值，其余 Handle 原样返回。
     *  独立 Value out；出错时返回原值，调用方据此保持栈槽不变。 */
    public Value derefRValue(State s, Value v) {
        if (v.type != Value.Type.Handle) return v;
        int before = s.errors.size();
        Value out = mgr.readValue(s, v);
        if (out == null || s.errors.size() > before) return v;
        return out;
    }

    /** Assign：右值先 deref；Handle 目标写宿主字段，Identifier 目标写变量槽。 */
    private void assign(State s) {
        int n = s.stack.size();
        if (n < 2) { s.addError("stack underflow. "); return; }
        Value target = s.stack.get(n - 2);
        int before = s.errors.size();
        Value val = derefRValue(s, s.stack.get(n - 1));
        if (s.errors.size() > before) return;
        if (target.type == Value.Type.Handle) {
            mgr.assign(s, target, val);
        } else if (target.type == Value.Type.Identifier) {
            s.variables[(int) target.integer] = val;
        } else {
            s.addError("no implement for value type. ");
            return;
        }
        if (s.errors.size() > before) return;
        s.stack.remove(n - 1);
        s.stack.remove(n - 2);
    }

    /** At：key 是右值（链内描述符逐层解引用），container 是绑定引用、不能 deref。 */
    private void at(State s) {
        int keyNum = s.prog.opcodes.get(++s.i);
        if (keyNum != 1) { s.addError("no implement for key num != 1. "); return; }
        int n = s.stack.size();
        if (n < 2) { s.addError("stack underflow. "); return; }
        Value container = s.stack.get(n - 2);
        int before = s.errors.size();
        Value key = derefRValue(s, s.stack.get(n - 1));
        if (s.errors.size() > before) return;
        Value result;
        if (container.type == Value.Type.Handle) {
            result = mgr.at(s, container, key);
            if (result == null || s.errors.size() > before) return;
        } else {
            // 保留内置 At 对 String / BinArr 的语义（脚本本身用不到，但其它 op 无法借用）。
            if (key.type != Value.Type.Integer) { s.addError("index must be integer. "); return; }
            long index = key.integer;
            if (container.type != Value.Type.String && container.type != Value.Type.BinArr) {
                s.addError("no implement for container type. ");
                return;
            }
            if (index < 0 || index >= container.string.length()) {
                s.addError("index out of range. ");
                return;
            }
            int ch = container.string.charAt((int) index);
            result = container.type == Value.Type.BinArr
                   ? Value.ofInt(ch & 0xff) : Value.ofInt(ch);
        }
        s.stack.remove(n - 1);
        s.stack.remove(n - 2);
        s.stack.add(result);
    }

    /** Call：实参 deref 后整包交给宿主/构造器；callee 槽先置 Null 占位，方法帧
     *  弹栈时回填返回值（构造器帧直接把新对象写回该槽）。 */
    private void call(State s) {
        int argNum = s.prog.opcodes.get(++s.i);
        int n = s.stack.size();
        if (n < argNum + 1) { s.addError("stack underflow. "); return; }
        Value callee = s.stack.get(n - argNum - 1);
        Value[] args = new Value[argNum];
        for (int k = 0; k < argNum; ++k) args[k] = s.stack.get(n - argNum + k);
        int before = s.errors.size();
        for (int k = 0; k < argNum; ++k) {
            args[k] = derefRValue(s, args[k]);
            if (s.errors.size() > before) return;
        }
        Value out;
        if (callee.type == Value.Type.Handle) {
            out = mgr.call(s, callee, args);
        } else if (callee.type == Value.Type.HostFn) {
            out = callee.func.call(callee.object, args);
        } else {
            s.addError("\"Call\" can only call a function. ");
            return;
        }
        if (out == null || s.errors.size() > before) return;
        for (int j = 0; j < argNum; ++j) s.stack.remove(s.stack.size() - 1);
        s.stack.set(s.stack.size() - 1, out); // callee 槽：Null 占位 / 新对象
    }

    /** Return：返回值是右值，逐个 deref 后进 returns。 */
    private void ret(State s) {
        int num = s.prog.opcodes.get(++s.i);
        int n = s.stack.size();
        if (num < 0 || num > n) { s.addError("stack underflow. "); return; }
        Value[] vals = new Value[num];
        int before = s.errors.size();
        for (int k = 0; k < num; ++k) {
            vals[k] = derefRValue(s, s.stack.get(n - num + k));
            if (s.errors.size() > before) return;
        }
        s.returns.clear();
        for (Value v : vals) s.returns.add(v);
        s.i = s.prog.opcodes.size();
    }
}
