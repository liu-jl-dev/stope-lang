package demo.gc06;

import java.util.ArrayList;
import java.util.Collections;
import java.util.IdentityHashMap;
import java.util.List;
import java.util.Set;
import java.util.function.Consumer;
import java.util.function.Supplier;

import demo.gc06.Model.GcNode;
import demo.gc06.Model.Obj;
import stope.BasicVM.Value;

/** GC 分配器（对应 cpp/demo/06-gc/ 的 ObjectAllocator）。
 *
 * 引用计数的口径：VM 对 Handle 的复制不通知宿主，所以「此刻哪些 Handle 在栈/变量里」
 * 只能靠扫描得知。refCount = 字段引用（setField 精确维护）+ 根引用（安全点同步）。
 * 安全点 = 每个 obj:* 开口入口 + collect 入口；**先加后删**——删除触发的级联发生在
 * 刚扫描完、根集合新鲜的瞬间，此时计数归零必然意味着 VM 侧再无 Handle。 */
public final class ObjectAllocator {
    private final GcNode anchor = new GcNode();
    /** 当前认定的根集合（身份语义，不用 equals）。 */
    public final Set<GcNode> rootSet = Collections.newSetFromMap(new IdentityHashMap<>());
    /** 宿主长期持有的装配期描述符：永久 +1 引用，Collect 恒标记。 */
    public final List<GcNode> pinned = new ArrayList<>();
    public long aliveCount = 0;      // 链上 GC 节点数（业务对象 + 描述符）
    public long maxNodes = 0;        // gc 节点上限；0 = 不限
    public boolean collecting = false; // Collect 重入守卫
    public long lastFreed = 0;       // 上次 Collect 释放数（诊断用）
    private final List<GcNode> trash = new ArrayList<>(); // 已摘链待冲刷：防止名单悬空

    /** 安全点根扫描：宿主注册，枚举全部在册 State 的 variables/stack/returns。 */
    public Supplier<List<GcNode>> gatherRoots;
    /** 回收前回调：跑 <delete>（析构）。 */
    public Consumer<Obj> onFree;

    public ObjectAllocator() {
        anchor.prev = anchor;
        anchor.next = anchor;
    }

    /** 新节点挂链尾返回：refCount=0、classId=-1；顶到上限先 Collect。 */
    public Obj newObject() {
        if (!collecting && maxNodes != 0 && aliveCount >= maxNodes) collect();
        if (maxNodes != 0 && aliveCount >= maxNodes) return null;
        Obj obj = new Obj();
        obj.next = anchor;
        obj.prev = anchor.prev;
        anchor.prev.next = obj;
        anchor.prev = obj;
        ++aliveCount;
        return obj;
    }

    /** 宿主长期持有：+1 且 Collect 恒标记。 */
    public void pin(GcNode obj) {
        if (!obj.dead) {
            pinned.add(obj);
            obj.refCount += 1;
        }
    }

    /** 安全点：重建根集合（先加后删）。 */
    public void syncRoots() {
        if (gatherRoots == null || collecting) return;
        List<GcNode> found = gatherRoots.get();

        // 先加：本轮新发现的根 +1（同一对象在多个槽位出现只记一次根）。
        for (GcNode o : found) {
            if (o.dead) continue; // 防御：死对象不可达
            if (rootSet.add(o)) o.refCount += 1;
        }
        // 后删：上一轮的根这轮没再出现 -> -1，归零立即级联。
        Set<GcNode> foundSet = Collections.newSetFromMap(new IdentityHashMap<>());
        foundSet.addAll(found);
        List<GcNode> stale = new ArrayList<>();
        for (GcNode o : rootSet) if (!foundSet.contains(o)) stale.add(o);
        for (GcNode o : stale) {
            rootSet.remove(o);
            if (o.dead) continue;
            o.refCount -= 1;
            if (o.refCount < 1) freeNow((Obj) o);
        }
        flushTrash();
    }

    /** Handle 引用 +/-1（其它类型是空操作）。DelRef 归零立即级联释放。 */
    public void addRef(Value v) {
        GcNode o = nodeOf(v);
        if (o != null && !o.dead) o.refCount += 1;
    }

    public void delRef(Value v) {
        GcNode o = nodeOf(v);
        if (o == null || o.dead) return;
        o.refCount -= 1;
        if (o.refCount < 1) freeNow((Obj) o);
    }

    /** 字段写入：旧值先减（可能级联），再挂新值。 */
    public void setField(Obj obj, int index, Value v) {
        delRef(obj.fields[index]);
        obj.fields[index] = v;
        addRef(v);
    }

    /** 计数归零路径：字段 Handle 递减，归零的子对象级联释放。 */
    private void freeNow(Obj obj) {
        if (obj.dead) return;
        if (onFree != null) onFree.accept(obj); // <delete> 先跑：字段还完整可读
        for (int k = 0; k < obj.fields.length; ++k) {
            GcNode child = nodeOf(obj.fields[k]);
            if (child != null && !child.dead) {
                child.refCount -= 1;
                if (child.refCount < 1) freeNow((Obj) child); // 级联
            }
            obj.fields[k] = Value.NULL;
        }
        unlink(obj);
        trash.add(obj); // 只摘链不销毁：调用方名单里的指针仍有效
    }

    /** sweep 路径：子引用只减计数不级联（真死透的子对象同轮就会被收走）。 */
    private void freeSweep(Obj obj) {
        if (obj.dead) return;
        if (onFree != null) onFree.accept(obj);
        for (int k = 0; k < obj.fields.length; ++k) {
            GcNode child = nodeOf(obj.fields[k]);
            if (child != null && !child.dead && child.refCount > 0) child.refCount -= 1;
            obj.fields[k] = Value.NULL;
        }
        unlink(obj);
        trash.add(obj);
    }

    private void unlink(GcNode obj) {
        obj.prev.next = obj.next;
        obj.next.prev = obj.prev;
        obj.dead = true;
        --aliveCount;
    }

    /** 统一冲刷延迟删除名单；Java 侧只清名单，内存交给引擎 GC。 */
    private void flushTrash() { trash.clear(); }

    /** 迭代式标记：沿字段 Handle 铺开，显式栈防深对象图爆栈。 */
    private void markFrom(GcNode root) {
        if (root.dead || root.mark != 0) return;
        List<GcNode> work = new ArrayList<>();
        work.add(root);
        root.mark = 1;
        while (!work.isEmpty()) {
            Obj o = (Obj) work.remove(work.size() - 1);
            for (Value v : o.fields) {
                GcNode c = nodeOf(v);
                if (c != null && !c.dead && c.mark == 0) {
                    c.mark = 1;
                    work.add(c);
                }
            }
        }
    }

    /** 标记清除：循环引用的兜底。先从根与 pinned 标记，再收集未标记者。 */
    public void collect() {
        if (collecting) return;
        syncRoots(); // 收集前根集合先刷新到最新
        collecting = true;
        lastFreed = 0;

        for (GcNode p : pinned) markFrom(p);
        for (GcNode r : rootSet) markFrom(r);

        // 先收集死对象名单再逐个回收：析构可能读写字段，不能边走链表边摘。
        List<Obj> doomed = new ArrayList<>();
        for (GcNode h = anchor.next; h != anchor; h = h.next) {
            if (h.mark == 0) doomed.add((Obj) h);
        }
        for (Obj o : doomed) {
            if (!o.dead) { // 前面的析构可能已级联/重入收走它
                freeSweep(o);
                ++lastFreed;
            }
        }
        for (GcNode h = anchor.next; h != anchor; h = h.next) h.mark = 0;

        collecting = false;
        flushTrash();
    }

    /** 诊断：走一遍链表，报告存活对象与描述符。 */
    public void reportAlive() {
        long objs = 0, descs = 0;
        for (GcNode h = anchor.next; h != anchor; h = h.next) {
            if (((Obj) h).classId >= 0) ++objs; else ++descs;
        }
        System.out.println("[gc] alive: " + objs + " object(s), " + descs
                           + " descriptor(s), root set " + rootSet.size());
        for (GcNode h = anchor.next; h != anchor; h = h.next) {
            Obj o = (Obj) h;
            System.out.println("  node#" + o.selfId + "  class " + o.classId
                               + "  refCount " + o.refCount);
        }
    }

    /** 只有 Handle 且载荷是 GC 节点才算对象引用。 */
    private static GcNode nodeOf(Value v) {
        if (v.type == Value.Type.Handle && v.object instanceof GcNode) return (GcNode) v.object;
        return null;
    }

    public static Obj objOf(Value v) {
        GcNode n = nodeOf(v);
        return n == null ? null : (Obj) n;
    }
}
