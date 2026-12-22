//! 编译器：把 AST 编译成 `Program` —— 对齐 `python/stope/compiler.py`
//! / `cpp/src/compiler.cpp`（C++ 为权威实现）。
//!
//! 【PushValue 与 PushId 的分工】`PushId` 压的是**槽位引用**（左值），只有两处产生：
//! 「有赋值的 let」左侧、`Assign` 左端是裸标识符时。其余读变量一律 `PushValue`。
//!
//! 【preExports】每个名字按给定顺序占一个「永不回收」的槽位；空名字与重名都是编译
//! 错误（行号记 0：这些名字不来自源码）。

use crate::ast::{self, Expr, Prog, Stmt};
use crate::common::Result as StopeResult;
use crate::expr_optim::{is_const_expr, truthy};
use crate::opcode::{CustomOpcodeConfig, Opcode};
use crate::program::Program;
use crate::token::TokenType;
use std::collections::{BinaryHeap, HashMap, HashSet};
use std::rc::Rc;

// OQ-2：条件是否为「解析期折叠后的字面量常量」；是则按语言真值表给出静态真值
// （Some），否则 None。truthy（expr_optim）是真值表的单一实现，这里只补常量
// 判断。对齐 cpp/src/compiler.cpp 的 constCondTruth。
fn const_cond_truth(e: &Expr) -> Option<bool> {
    if !is_const_expr(e) {
        return None;
    }
    Some(truthy(e))
}
// ====================================================================
// 作用域

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
enum ScopeKind {
    Block,
    File,
    While,
}

#[derive(Debug, Clone)]
struct Scope {
    kind: ScopeKind,
    /// 名字作用域：标识符 → 变量总表中的索引（While 不参与名字查找）
    id_map: HashMap<String, i32>,
    /// 名字 → 声明序号（`decl_counter` 的全局值，跨 scope 可比）。
    /// defer 的「冻结名字绑定」靠它判定：本地名字若序号晚于 defer 语句处的
    /// 基线，则对载荷不可见（OQ-8：不再报错，按隐式导出宿主变量处理）。
    /// 隐式导出（从未声明的宿主变量）记 -1，豁免检查。
    id_order: HashMap<String, i32>,
    /// defer 语句在本 scope 的登记（载荷、defer 行号、登记时的声明序号基线）。
    /// 退出点（块尾 / break / continue / return）由 `splice_defers` 逆序拼接
    /// —— 运行时没有 defer 栈，顺序在编译期物化。
    defers: Vec<Deferred>,
    /// 该 scope 是否为 defer 载荷的隐式作用域：break / continue / return 不得
    /// 跨越它（break/continue 的目标循环在载荷外 → 报错；return 在载荷内一律报错）。
    is_defer_payload: bool,
    /// While：continue 跳回这里（循环开头）
    start_index: i32,
    /// While：待回填的 break 跳转目标（code 中的操作数位置）
    break_indices: Vec<i32>,
    /// OQ-13：continue 占位，循环末尾回填到 step / next
    continue_indices: Vec<i32>,
    /// OQ-13：整环退出清理原始指令片段
    exit_cleanup: Vec<i32>,
}

/// 一条 defer 登记。载荷存**克隆**的语句节点：编译期 AST 只读，克隆与 C++
/// 持指针等价，还能让作用域栈的借用模型保持简单（不必给 `Compiler` 挂生命周期）。
#[derive(Debug, Clone)]
struct Deferred {
    stmt: Option<Stmt>,
    line: i32,
    order_baseline: i32,
}

impl Scope {
    fn new(kind: ScopeKind) -> Self {
        Scope {
            kind,
            id_map: HashMap::new(),
            id_order: HashMap::new(),
            defers: Vec::new(),
            is_defer_payload: false,
            start_index: 0,
            break_indices: Vec::new(),
            continue_indices: Vec::new(),
            exit_cleanup: Vec::new(),
        }
    }
}

/// 最小堆：变量索引回收用，保证总是复用最小的空位。
#[derive(Debug, Default)]
struct MinHeap {
    data: BinaryHeap<std::cmp::Reverse<i32>>,
    members: HashSet<i32>,
}

impl MinHeap {
    fn is_empty(&self) -> bool {
        self.data.is_empty()
    }
    fn push(&mut self, v: i32) {
        self.data.push(std::cmp::Reverse(v));
        self.members.insert(v);
    }
    fn pop(&mut self) -> i32 {
        let v = self.data.pop().unwrap().0;
        self.members.remove(&v);
        v
    }
    fn has(&self, v: i32) -> bool {
        self.members.contains(&v)
    }
}

/// 变量分配器：所有变量统一编号；块结束时索引进入回收堆复用。
///
/// `new_unique_var` **不参与回收** —— 它给 export 与「未声明就使用的标识符」用。
#[derive(Debug, Default)]
struct VariableAllocator {
    vars: Vec<String>,
    recycled: MinHeap,
}

impl VariableAllocator {
    fn num(&self) -> i32 {
        self.vars.len() as i32
    }
    fn new_var(&mut self) -> i32 {
        if !self.recycled.is_empty() {
            let idx = self.recycled.pop();
            self.vars[idx as usize] = String::new();
            return idx;
        }
        let i = self.vars.len() as i32;
        self.vars.push(String::new());
        i
    }
    fn new_unique_var(&mut self, name: &str) -> i32 {
        let i = self.vars.len() as i32;
        self.vars.push(name.to_string()); // 不回收：导出变量必须一直占着一个位置
        i
    }
    fn free_var(&mut self, idx: i32) {
        if self.recycled.has(idx) {
            return; // 同一索引不重复回收
        }
        self.recycled.push(idx);
    }
}

/// 只记「相对变化」，最大值最后落到 `Program.required_stack_size`。
#[derive(Debug, Default)]
struct StackSizeManager {
    size: i32,
    max_size: i32,
}

impl StackSizeManager {
    fn inc(&mut self, n: i32) {
        self.size += n;
        if self.size > self.max_size {
            self.max_size = self.size;
        }
    }
    fn dec(&mut self, n: i32) {
        self.size -= n;
    }
    /// 分支汇合：某条路径被 GoTo 送走以后，把 size 扳回到「从别处跳到这里」时应有的
    /// 深度，否则 if / 短路运算符会把容量算成各分支深度之和。
    fn converge(&mut self, depth: i32) {
        self.size = depth;
    }
}

// ==================== `.` 取成员的两种语法糖（OQ-11）====================
// 两种模式都只是编译期的名字改写，与对象模型无关：
//   Subscript：a.m → a["m"]，即 At(a, String("m"))
//   Prefix   ：a.m → __obj:at:m[a]，即 At(Ident("__obj:at:m"), a)
/// 降级模式。
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum MemberAccessMode {
    Subscript,
    Prefix,
}

/// `.` 的降级配置。Rust 没有默认参数：保留 `new`/`reset` 原签名让旧调用照常
/// 编译，另给带尾部配置参数的 `new_with_member_access`/`reset_with_member_access`；
/// 配置本身也是公开字段，可直接改。
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct MemberAccessConfig {
    pub mode: MemberAccessMode,
    /// Prefix 模式用的前缀，拼在成员名前；以冒号结尾。
    pub prefix: String,
}

impl Default for MemberAccessConfig {
    fn default() -> Self {
        MemberAccessConfig { mode: MemberAccessMode::Subscript, prefix: "__obj:at:".to_string() }
    }
}

/// OQ-13：for-in 前缀配置，与 MemberAccessConfig 同构。
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct IteratorConfig {
    pub prefix: String,
}
impl Default for IteratorConfig {
    fn default() -> Self {
        IteratorConfig { prefix: "__iter:".to_string() }
    }
}

/// `Compiler(custom)` → `compile` 把 AST 写进一个 `Program`。
pub struct Compiler {
    custom_opcodes: Option<Rc<CustomOpcodeConfig>>,
    /// `.` 的语法糖配置（默认 Subscript）。
    pub member_access: MemberAccessConfig,
    pub iterator: IteratorConfig,
    pub errors: Vec<String>,
    var_alloc: VariableAllocator,
    stack_size_mgr: StackSizeManager,
    scope_stack: Vec<Scope>,
    cur_line: i32,
    /// 全局声明序号：`declare_local` / `declare_exported`（非隐式）时递增。
    /// defer 的「冻结名字绑定」靠它判定「在 defer 之后才声明」（OQ-8：不可见
    /// 名字不再报错，按隐式导出宿主变量处理）。
    decl_counter: i32,
    /// 正在拼接的 defer 载荷的声明序号基线；-1 = 不在拼接中。载荷解析本地名
    /// 字时，命中条目的序号 >= 它 → 对载荷不可见。
    defer_order_floor: i32,
    /// 当前拼接的 defer 语句行号（冻结绑定报错归到 defer 那一行）。
    defer_err_line: i32,
    /// 刚访问完的语句是否终止控制流（return / break / continue / 真死循环）。
    /// 死代码消除：终止语句之后的语句不再发射，defer 也不再登记。
    stmt_terminates: bool,
    /// 最内层 while 体里是否出现过本层 break（死循环判定用；按 while 保存/恢复）
    saw_break: bool,
}

impl Compiler {
    pub fn new(custom: Option<Rc<CustomOpcodeConfig>>) -> Self {
        Compiler {
            custom_opcodes: custom,
            member_access: MemberAccessConfig::default(),
            iterator: IteratorConfig::default(),
            errors: Vec::new(),
            var_alloc: VariableAllocator::default(),
            stack_size_mgr: StackSizeManager::default(),
            scope_stack: Vec::new(),
            cur_line: -1,
            decl_counter: 0,
            defer_order_floor: -1,
            defer_err_line: -1,
            stmt_terminates: false,
            saw_break: false,
        }
    }

    /// 带尾部配置参数的构造（等价于 C++ `Compiler(custom, memberAccess)`）。
    pub fn new_with_member_access(
        custom: Option<Rc<CustomOpcodeConfig>>,
        member_access: MemberAccessConfig,
    ) -> Self {
        let mut c = Self::new(custom);
        c.member_access = member_access;
        c
    }

    /// 与 C++ 的 `Compiler::Reset` 一致：清错误、换自定义指令表、成员配置回默认。
    pub fn reset(&mut self, custom: Option<Rc<CustomOpcodeConfig>>) {
        self.reset_with_member_access(custom, MemberAccessConfig::default());
    }

    /// 带尾部配置参数的 Reset（等价于 C++ `Reset(custom, memberAccess)`）。
    pub fn reset_with_member_access(
        &mut self,
        custom: Option<Rc<CustomOpcodeConfig>>,
        member_access: MemberAccessConfig,
    ) {
        self.errors.clear();
        self.custom_opcodes = custom;
        self.member_access = member_access;
        self.iterator = IteratorConfig::default();
    }

    /// 成员函数式设置：配置入口不随新配置项增长。
    pub fn set_member_access(&mut self, ma: MemberAccessConfig) {
        self.member_access = ma;
    }
    pub fn set_iterator_config(&mut self, it: IteratorConfig) {
        self.iterator = it;
    }
    pub fn set_custom_opcodes(&mut self, custom: Option<Rc<CustomOpcodeConfig>>) {
        self.custom_opcodes = custom;
    }

    // ---------------- 对外接口 ----------------

    /// 编译 `ast`，结果直接写进 `out`。
    ///
    /// 有错误时返回 `Result::Error` 并把 `out` 复原为空 —— 半成品 `Program` 跑不了。
    pub fn compile(&mut self, ast: &Prog, out: &mut Program, pre_exports: &[&str]) -> StopeResult {
        // reset_compile
        self.errors.clear();
        self.var_alloc = VariableAllocator::default();
        self.stack_size_mgr = StackSizeManager::default();
        self.scope_stack = vec![Scope::new(ScopeKind::File)];
        self.cur_line = -1;
        self.decl_counter = 0;
        self.defer_order_floor = -1;
        self.defer_err_line = -1;
        self.stmt_terminates = false;
        self.saw_break = false;
        out.clear();

        self.export_pre_exports(out, pre_exports);
        self.visit_prog(ast, out);
        // 顶层 defer：程序尾结算。程序以终止语句（return / 死循环等）结尾时
        // 这里不可达（return 出口已在 Return 分支结算过），再拼就是 Return
        // 之后的死代码——跳过；自然结束（fall-through）才需要这份结算。
        if !self.stmt_terminates {
            self.splice_defers(0, out);
        }
        self.scope_stack[0].defers.clear();
        if !self.errors.is_empty() {
            out.clear();
            return StopeResult::Error;
        }
        out.variable_num = self.var_alloc.num();
        out.required_stack_size = self.stack_size_mgr.max_size;
        StopeResult::Success
    }

    /// 预导出：必须在 reset 之后调用。走 `new_unique_var`，先于源码里任何变量分配。
    fn export_pre_exports(&mut self, out: &mut Program, names: &[&str]) {
        for n in names {
            // 行号记 0：这些名字不来自源码
            if n.is_empty() {
                self.error(0, "empty name in pre-exports. ");
                continue;
            }
            if self.file_scope().id_map.contains_key(*n) {
                self.error(0, &format!("duplicate export of \"{}\". ", n));
                continue;
            }
            let idx = self.var_alloc.new_unique_var(n);
            self.declare_exported(out, n, idx, false);
        }
    }

    // ---------------- 指令输出 ----------------

    fn code_size(&self, out: &Program) -> i32 {
        out.opcodes.len() as i32
    }

    fn emit_op(&self, out: &mut Program, op: Opcode) {
        out.opcodes.push(op as i32);
    }

    /// 写一个操作数（索引 / 跳转目标）。超出 int16 要报错，否则回绕出来的跳转目标
    /// 会把 VM 带飞。
    fn emit_index(&mut self, out: &mut Program, mut idx: i32) {
        if !(-32768..=32767).contains(&idx) {
            let line = self.cur_line;
            self.error(line, "compile output too large: index exceeds int16. ");
            idx = 0;
        }
        out.opcodes.push(idx);
    }

    /// 占位：先写 -1，回填时才知道目标。
    fn emit_placeholder(&self, out: &mut Program) -> i32 {
        out.opcodes.push(-1);
        out.opcodes.len() as i32 - 1
    }

    fn patch_index(&mut self, out: &mut Program, pos: i32, mut target: i32) {
        if !(-32768..=32767).contains(&target) {
            let line = self.cur_line;
            self.error(line, "compile output too large: jump target exceeds int16. ");
            target = 0;
        }
        out.opcodes[pos as usize] = target;
    }

    /// 常量入池：相同的值只存一份，返回索引。
    fn const_index_i64(&self, pool: &mut Vec<i64>, v: i64) -> i32 {
        if let Some(i) = pool.iter().position(|&c| c == v) {
            return i as i32;
        }
        pool.push(v);
        pool.len() as i32 - 1
    }

    fn const_index_f64(&self, pool: &mut Vec<f64>, v: f64) -> i32 {
        if let Some(i) = pool.iter().position(|&c| c == v) {
            return i as i32;
        }
        pool.push(v);
        pool.len() as i32 - 1
    }

    fn const_index_str(&self, pool: &mut Vec<String>, v: &str) -> i32 {
        if let Some(i) = pool.iter().position(|c| c == v) {
            return i as i32;
        }
        pool.push(v.to_string());
        pool.len() as i32 - 1
    }

    fn const_index_bytes(&self, pool: &mut Vec<Vec<u8>>, v: &[u8]) -> i32 {
        if let Some(i) = pool.iter().position(|c| c == v) {
            return i as i32;
        }
        pool.push(v.to_vec());
        pool.len() as i32 - 1
    }

    fn error(&mut self, line: i32, msg: &str) {
        self.errors.push(format!("line {}: {}", line, msg));
    }

    // ---------------- 作用域 ----------------

    fn push_block_scope(&mut self) {
        self.scope_stack.push(Scope::new(ScopeKind::Block));
    }

    fn push_while_scope(&mut self) -> usize {
        self.scope_stack.push(Scope::new(ScopeKind::While));
        self.scope_stack.len() - 1
    }

    fn pop_scope(&mut self) {
        self.scope_stack.pop();
    }

    fn top_block_scope(&mut self) -> Option<usize> {
        (0..self.scope_stack.len())
            .rev()
            .find(|&i| matches!(self.scope_stack[i].kind, ScopeKind::Block | ScopeKind::File))
    }

    fn find_ident_host(&self, name: &str) -> Option<usize> {
        (0..self.scope_stack.len()).rev().find(|&i| {
            matches!(self.scope_stack[i].kind, ScopeKind::Block | ScopeKind::File)
                && self.scope_stack[i].id_map.contains_key(name)
        })
    }

    /// 冻结名字绑定下的宿主查找（仅在拼接 defer 载荷时使用）。
    ///
    /// 最内层载荷根（栈中最靠内的 `is_defer_payload` 块）以内是载荷自己的内部
    /// 作用域，名字解析不过滤；它以外才应用「defer 语句处可见」的基线 —— 跳过
    /// 声明序号 >= floor 的本地名（那些在 defer 之后才声明，对载荷不可见）。
    fn find_ident_host_frozen(&self, name: &str, floor: i32) -> Option<usize> {
        let payload_idx =
            (0..self.scope_stack.len()).rev().find(|&i| self.scope_stack[i].is_defer_payload);
        (0..self.scope_stack.len()).rev().find(|&i| {
            let s = &self.scope_stack[i];
            if !(matches!(s.kind, ScopeKind::Block | ScopeKind::File)
                && s.id_map.contains_key(name))
            {
                return false;
            }
            if let Some(pi) = payload_idx {
                if i < pi {
                    // 登记 scope 一侧：跳过 defer 之后才声明的（遮蔽）。
                    // 基线 = 登记时的 declCounter（= 下一个待分配序号），所以
                    // 「order >= 基线」⟺ 在 defer 之后声明。隐式导出记 -1 豁免。
                    if let Some(&order) = s.id_order.get(name) {
                        if order >= 0 && order >= floor {
                            return false;
                        }
                    }
                }
            }
            true
        })
    }

    /// 拼接期间的名字解析（冻结绑定）。冻结查找命中 → 用冻结规则（名字→槽位
    /// 按 defer 语句位置定）。未命中 → 不再查 now、不再报 declared after
    /// （OQ-8，2026-11-08 定夺：后文声明的本地名不被捕获，按隐式导出宿主变量
    /// 处理，同未声明名字的路径）。FileScope 已有同名（后文顶层 let / export
    /// 声明的文件级变量）时无法再建同名宿主变量，报重复——行号归 defer 语句
    /// （冲突在 defer 绑定符号时就已注定；若 defer 先于顶层声明结算，则由后文
    /// `declare_local` 报 duplicate declaration，两处报错互斥）。返回 FileScope：
    /// 编译已失败，避免连锁隐式导出。都空 → 返回 None，调用方走隐式导出路径
    /// （新建宿主变量）。与 cpp/src/compiler.cpp 的 resolveAtSplice 一致。
    fn resolve_at_splice(&mut self, name: &str) -> Option<usize> {
        let frozen = self.find_ident_host_frozen(name, self.defer_order_floor);
        if frozen.is_some() {
            return frozen;
        }
        if self.scope_stack[0].id_map.contains_key(name) {
            let line = self.defer_err_line;
            self.error(line, &format!("duplicate export of \"{}\". ", name));
            return Some(0); // 编译已失败；返回宿主避免连锁隐式导出
        }
        None // 调用方走隐式导出路径（新建宿主变量）
    }

    /// 退出点结算：逆序拼接 `bs` 登记的 defer 载荷（LIFO，后登记先执行）。
    ///
    /// ⚠ 不清空 `bs.defers`：一个块可以有多个运行期出口（break / continue /
    /// return 各一处 + 块尾），每个出口都要拼一份自己的副本；只有块尾 / 程序尾
    /// 的「最终结算」由调用方在拼接后清空。某个载荷编译出错即停（错误去重：
    /// 载荷在每个退出点重编译，报一次就够）。
    fn splice_defers(&mut self, bs: usize, out: &mut Program) {
        if self.scope_stack[bs].defers.is_empty() || !self.errors.is_empty() {
            return;
        }
        let mut k = self.scope_stack[bs].defers.len();
        while k > 0 {
            k -= 1;
            if !self.errors.is_empty() {
                return; // 某个载荷编译出错即停，不再拼后续
            }
            let d = self.scope_stack[bs].defers[k].clone();
            let saved_floor = self.defer_order_floor;
            let saved_line = self.defer_err_line;
            self.defer_order_floor = d.order_baseline;
            self.defer_err_line = d.line;
            // 载荷包一层隐式作用域并打标记：break/continue/return 的越界检查
            // 靠它识别「从收尾代码里跳回主流程」。
            self.push_block_scope();
            let ps = self.scope_stack.len() - 1;
            self.scope_stack[ps].is_defer_payload = true;
            if let Some(stmt) = &d.stmt {
                self.visit_stmt(stmt, out);
            }
            // 载荷 scope 自己的 defers（直接嵌套 defer defer X 落在这里）：
            // 触发点 = 载荷 scope 结束 = 同一退出点，就地拼接。
            self.splice_defers(ps, out);
            let idxs: Vec<i32> = self.scope_stack[ps].id_map.values().copied().collect();
            self.pop_scope();
            for idx in idxs {
                self.var_alloc.free_var(idx);
            }
            self.defer_order_floor = saved_floor;
            self.defer_err_line = saved_line;
        }
    }

    fn file_scope(&mut self) -> &mut Scope {
        &mut self.scope_stack[0]
    }

    // ---------------- OQ-13：for 语句小工具 ----------------
    fn ensure_implicit_export(&mut self, out: &mut Program, name: &str) -> i32 {
        let existing = self.file_scope().id_map.get(name).copied();
        if let Some(idx) = existing {
            return idx;
        }
        let idx = self.var_alloc.new_unique_var(name);
        self.declare_exported(out, name, idx, true);
        idx
    }

    fn emit_pushed_slot(&mut self, out: &mut Program, idx: i32) {
        self.emit_op(out, Opcode::PushValue);
        self.emit_index(out, idx);
        self.stack_size_mgr.inc(1);
    }

    fn emit_host_call(&mut self, out: &mut Program, callee: i32, args: &[i32]) {
        self.emit_pushed_slot(out, callee);
        for &arg in args {
            self.emit_pushed_slot(out, arg);
        }
        self.emit_op(out, Opcode::Call);
        self.emit_index(out, args.len() as i32);
        self.stack_size_mgr.dec(args.len() as i32);
    }

    fn make_cleanup_ops(callee: i32, iter_idx: i32) -> Vec<i32> {
        vec![Opcode::PushValue as i32, callee,
             Opcode::PushValue as i32, iter_idx,
             Opcode::Call as i32, 1,
             Opcode::Pop as i32]
    }

    // ---------------- 语句遍历 ----------------

    fn visit_prog(&mut self, p: &Prog, out: &mut Program) {
        // 语句序列：终止语句（return / break / continue / 死循环）之后的语句
        // 在语言语义下执行不到——不再发射，也不登记它们的 defer（死代码消除）。
        // 序列的终止性 = 最后一条已发射语句。
        let mut terminated = false;
        for s in &p.stmts {
            if terminated {
                break;
            }
            self.stmt_terminates = false; // 每条语句先清零；终止语句的 visitor 置 true
            self.visit_stmt(s, out);
            terminated = self.stmt_terminates;
        }
        self.stmt_terminates = terminated;
    }

    fn visit_for_stmt(
        &mut self,
        line: i32,
        kind: ast::ForKind,
        init: &Option<Box<Stmt>>,
        cond: &Option<Box<Expr>>,
        step: &Option<Box<Stmt>>,
        ident: &str,
        expr: &Option<Box<Expr>>,
        prog: &Prog,
        out: &mut Program,
    ) {
        let _ = line;
        let ws = self.push_while_scope();
        self.push_block_scope();
        let wrapper = self.scope_stack.len() - 1;
        let mut slot_map: Vec<(String, i32)> = Vec::new();
        let mut iter_idx = -1;
        if kind == ast::ForKind::In {
            let p = self.iterator.prefix.clone();
            for tail in ["create", "at_end", "value", "next", "delete"] {
                let name = format!("{}{}", p, tail);
                let idx = self.ensure_implicit_export(out, &name);
                slot_map.push((tail.to_string(), idx));
            }
            iter_idx = self.var_alloc.new_var(); // 内部槽，不进 id_map
            self.emit_op(out, Opcode::PushId);
            self.emit_index(out, iter_idx);
            self.stack_size_mgr.inc(1);
            let create = slot_map.iter().find(|x| x.0 == "create").unwrap().1;
            self.emit_host_call(out, create, &[]);
            self.emit_op(out, Opcode::Assign);
            self.stack_size_mgr.dec(2);
            let delete = slot_map.iter().find(|x| x.0 == "delete").unwrap().1;
            self.scope_stack[ws].exit_cleanup = Self::make_cleanup_ops(delete, iter_idx);
        } else if let Some(init_stmt) = init {
            self.visit_stmt(init_stmt, out);
        }

        self.scope_stack[ws].start_index = self.code_size(out);
        let mut cond_pos = -1;
        if kind == ast::ForKind::In {
            let at_end = slot_map.iter().find(|x| x.0 == "at_end").unwrap().1;
            self.emit_host_call(out, at_end, &[iter_idx]);
            self.emit_op(out, Opcode::Not); // at_end 真 = 耗尽；If 是假才跳
            self.emit_op(out, Opcode::If);
            self.stack_size_mgr.dec(1);
            cond_pos = self.emit_placeholder(out);
        } else if let Some(c) = cond {
            self.visit_expr(c, out);
            self.emit_op(out, Opcode::If);
            self.stack_size_mgr.dec(1);
            cond_pos = self.emit_placeholder(out);
        }

        let saved_saw_break = self.saw_break;
        self.saw_break = false;
        if kind == ast::ForKind::In {
            self.push_block_scope();
            let bs = self.scope_stack.len() - 1;
            let var_idx = self.var_alloc.new_var();
            if self.scope_stack[bs].id_map.contains_key(ident) {
                self.error(line, &format!("duplicate declaration of '{}'. ", ident));
                self.var_alloc.free_var(var_idx);
            } else {
                self.declare_local(bs, ident, var_idx);
                self.emit_op(out, Opcode::PushId);
                self.emit_index(out, var_idx);
                self.stack_size_mgr.inc(1);
                let value = slot_map.iter().find(|x| x.0 == "value").unwrap().1;
                self.emit_host_call(out, value, &[iter_idx]);
                self.emit_op(out, Opcode::Assign);
                self.stack_size_mgr.dec(2);
            }
            self.visit_prog(prog, out);
            if !self.stmt_terminates {
                self.splice_defers(bs, out);
            }
            self.scope_stack[bs].defers.clear();
            let freed: Vec<i32> = self.scope_stack[bs].id_map.values().copied().collect();
            self.pop_scope();
            for idx in freed {
                self.var_alloc.free_var(idx);
            }
        } else {
            self.visit_body_as_block(prog, out);
        }
        let body_term = self.stmt_terminates;
        let body_saw_break = self.saw_break;
        self.saw_break = saved_saw_break;

        let emit_step = !body_term || !self.scope_stack[ws].continue_indices.is_empty();
        let step_start = self.code_size(out);
        if emit_step {
            if kind == ast::ForKind::In {
                let next = slot_map.iter().find(|x| x.0 == "next").unwrap().1;
                self.emit_host_call(out, next, &[iter_idx]);
                self.emit_op(out, Opcode::Pop);
                self.stack_size_mgr.dec(1);
            } else if let Some(st) = step {
                self.visit_stmt(st, out);
            }
            self.emit_op(out, Opcode::GoTo);
            let start = self.scope_stack[ws].start_index;
            self.emit_index(out, start);
        }
        let continues: Vec<i32> = self.scope_stack[ws].continue_indices.clone();
        let start = self.scope_stack[ws].start_index;
        for pos in continues {
            self.patch_index(out, pos, if emit_step { step_start } else { start });
        }

        let loop_end = self.code_size(out);
        let cleanup = self.scope_stack[ws].exit_cleanup.clone();
        out.opcodes.extend(cleanup);
        let breaks: Vec<i32> = self.scope_stack[ws].break_indices.clone();
        for pos in breaks {
            self.patch_index(out, pos, loop_end);
        }
        if cond_pos >= 0 {
            self.patch_index(out, cond_pos, loop_end);
        }

        self.stmt_terminates = kind == ast::ForKind::Classic && cond.is_none() && !body_saw_break;
        let freed: Vec<i32> = self.scope_stack[wrapper].id_map.values().copied().collect();
        self.pop_scope(); // wrapper
        for idx in freed {
            self.var_alloc.free_var(idx);
        }
        if iter_idx >= 0 {
            self.var_alloc.free_var(iter_idx);
        }
        self.pop_scope(); // WhileScope
    }

    fn visit_stmt(&mut self, s: &Stmt, out: &mut Program) {
        self.cur_line = s.line();
        match s {
            Stmt::ExprStmt { expr, .. } => {
                self.visit_expr(expr, out);
                self.emit_op(out, Opcode::Pop);
                self.stack_size_mgr.dec(1);
            }
            Stmt::Let { line, has_assign, idents, expr } => {
                let Some(bs) = self.top_block_scope() else { return };
                if *has_assign {
                    // let a = expr; —— 只有一个标识符
                    if idents.is_empty() {
                        return;
                    }
                    let name = &idents[0];
                    if self.scope_stack[bs].id_map.contains_key(name) {
                        self.error(*line, &format!("duplicate declaration of '{}'. ", name));
                        return;
                    }
                    // 不要 visit 标识符本身（那会生成 PushValue 取值），这里是要绑定到新变量
                    let idx = self.var_alloc.new_var();
                    self.declare_local(bs, name, idx);
                    self.emit_op(out, Opcode::PushId);
                    self.emit_index(out, idx);
                    self.stack_size_mgr.inc(1);
                    if let Some(e) = expr {
                        self.visit_expr(e, out);
                    }
                    self.emit_op(out, Opcode::Assign);
                    self.stack_size_mgr.dec(2);
                } else {
                    for nm in idents {
                        if self.scope_stack[bs].id_map.contains_key(nm) {
                            self.error(*line, &format!("duplicate declaration of '{}'. ", nm));
                            continue;
                        }
                        let idx = self.var_alloc.new_var();
                        self.declare_local(bs, nm, idx);
                    }
                }
            }
            Stmt::Return { line, exprs } => {
                // defer 边界：return 的终点是整个程序，在载荷内必然越界，一律报错。
                if self.scope_stack.iter().any(|sc| sc.is_defer_payload) {
                    self.error(*line, "\"return\" cannot be used in a defer statement. ");
                    return;
                }
                // 顺序：先结算，再求返回值，最后 Return（结算 → PushValue → Return）。
                // 结算先于退出动作，与块退出一致——defer 可以影响返回值。
                for i in (0..self.scope_stack.len()).rev() {
                    if matches!(self.scope_stack[i].kind, ScopeKind::Block | ScopeKind::File) {
                        self.splice_defers(i, out);
                    } else if self.scope_stack[i].kind == ScopeKind::While {
                        let cleanup = self.scope_stack[i].exit_cleanup.clone();
                        out.opcodes.extend(cleanup);
                    }
                }
                for e in exprs {
                    self.visit_expr(e, out);
                }
                self.emit_op(out, Opcode::Return);
                self.emit_index(out, exprs.len() as i32);
                out.max_return_num = out.max_return_num.max(exprs.len() as i32);
                self.stmt_terminates = true;
                // Return 会让 VM 直接跳到 code 末尾，栈上的返回值不回收
            }
            Stmt::Export { line, idents } => {
                if self.scope_stack.len() > 1 {
                    self.error(*line, "\"export\" can only be used at top scope. ");
                }
                for name in idents {
                    if self.file_scope().id_map.contains_key(name) {
                        self.error(*line, &format!("duplicate export of \"{}\". ", name));
                        continue;
                    }
                    let idx = self.var_alloc.new_unique_var(name);
                    self.declare_exported(out, name, idx, false);
                }
            }
            Stmt::Block { prog, .. } => {
                self.push_block_scope();
                let bs = self.scope_stack.len() - 1;
                self.visit_prog(prog, out);
                // 块尾结算：本 scope 的 defer 在这里执行（LIFO）。块体以终止语句
                // 结尾时这里不可达（return 出口已结算、break/continue 出口就地
                // 结算过）——跳过，避免拼出不可达的副本。
                if !self.stmt_terminates {
                    self.splice_defers(bs, out);
                }
                self.scope_stack[bs].defers.clear(); // 最终结算：途中出口已各拼过副本
                // 先取回本块登记的局部变量再弹栈（对齐 python：pop 前存下 bs 引用）
                let idxs: Vec<i32> = self.scope_stack[bs].id_map.values().copied().collect();
                self.pop_scope();
                for idx in idxs {
                    self.var_alloc.free_var(idx); // 回收局部变量索引
                }
            }
            Stmt::If { cond, first_prog, elifs, else_prog, .. } => {
                // OQ-2（对齐 cpp/src/compiler.cpp 的 onVisitIfStmt）：字面量条件
                // 折叠。条件是常量字面量时按真值表静态判定——常量真只发该分支
                // （零条件、零跳转指令），常量假整支消除（体不访问，其中的
                // defer 不登记，与死代码消除一致）；链上遇到非常量条件才走普通
                // 发射路径，其后不再折（非常量打头时保守：嵌套折叠的收益不抵
                // 多路回填的复杂度）。常量真的分支体是链的最后一段发射——体
                // 走完就到链尾，不需要出口 GoTo。
                let mut goto_end_indices: Vec<i32> = Vec::new();
                let mut pending_false: i32 = -1; // 上一个「条件为假」占位（-1 = 无）
                let mut all_bodies_terminate = true;
                let mut any_body_emitted = false;
                let mut fallthrough_resolved = false; // 「一路为假」的落空路径被 else / 常量真接住
                let mut chain_ended = false; // 常量真之后整条链不可达

                if let Some(t) = const_cond_truth(cond) {
                    if t { // 常量真：整条链只剩这一个分支体
                        self.visit_if_branch(first_prog, out, &mut all_bodies_terminate, &mut any_body_emitted);
                        fallthrough_resolved = true;
                        chain_ended = true;
                    }
                    // 常量假：跳过，看 elifs / else
                } else { // 非常量：普通发射
                    self.visit_expr(cond, out);
                    self.emit_op(out, Opcode::If);
                    self.stack_size_mgr.dec(1);
                    pending_false = self.emit_placeholder(out); // 条件为假时跳到这里
                    if !self.visit_if_branch(first_prog, out, &mut all_bodies_terminate, &mut any_body_emitted) {
                        // 分支走完会落到这里，需要跳出整个 if；终止则尾跳是死代码
                        self.emit_op(out, Opcode::GoTo);
                        goto_end_indices.push(self.emit_placeholder(out));
                    }
                }
                for ei in elifs {
                    // 常量真之后整条链不可达：跳过，不访问。（Rust AST 的
                    // elif.cond 非 Option，没有 C++ 的 cond == nullptr 分支。）
                    if chain_ended {
                        continue;
                    }
                    if let Some(t) = const_cond_truth(&ei.cond) {
                        if t { // 常量真：之前的假路径在这里进体，链到此为止
                            self.close_pending_false(out, &mut pending_false);
                            self.visit_if_branch(&ei.prog, out, &mut all_bodies_terminate, &mut any_body_emitted);
                            fallthrough_resolved = true;
                            chain_ended = true; // 其后的 elif / else 不可达
                        }
                        // 常量假：跳过该分支（pending_false 留给下一个真分支 / else 回填）
                        continue;
                    }
                    self.close_pending_false(out, &mut pending_false); // 假路径从上一个占位跳到本分支条件处
                    self.visit_expr(&ei.cond, out);
                    self.emit_op(out, Opcode::If);
                    self.stack_size_mgr.dec(1);
                    pending_false = self.emit_placeholder(out);
                    if !self.visit_if_branch(&ei.prog, out, &mut all_bodies_terminate, &mut any_body_emitted) {
                        self.emit_op(out, Opcode::GoTo);
                        goto_end_indices.push(self.emit_placeholder(out));
                    }
                }
                if !chain_ended {
                    if let Some(ep) = else_prog {
                        self.close_pending_false(out, &mut pending_false);
                        self.visit_if_branch(ep, out, &mut all_bodies_terminate, &mut any_body_emitted);
                        fallthrough_resolved = true;
                    }
                }
                if pending_false >= 0 { // 链以非常量条件结尾且无 else：假路径跳到链尾
                    let end = self.code_size(out);
                    self.patch_index(out, pending_false, end);
                }
                let end = self.code_size(out);
                for pos in goto_end_indices {
                    self.patch_index(out, pos, end);
                }
                // if 语句的终止性：所有可达分支体终止，且「一路为假」的落空路径
                // 被 else / 常量真接住——否则那条路径直接落到 if 之后，不算终止。
                self.stmt_terminates = any_body_emitted && all_bodies_terminate && fallthrough_resolved;
            }
            Stmt::While { cond, prog, .. } => {
                // OQ-2（对齐 cpp/src/compiler.cpp 的 onVisitWhileStmt）：常量条件
                // 折叠——常量真折叠为无条件循环（其后语句按真死循环消除），常量
                // 假整环消除（体不访问，其中的 defer 不登记）。
                let truth = cond.as_deref().and_then(const_cond_truth);
                let cond_const = truth.is_some();
                let eliminate = truth == Some(false);

                let ws = self.push_while_scope();
                self.scope_stack[ws].start_index = self.code_size(out); // continue 回到这里
                let mut case_goto_end_pos = -1;
                if cond.is_some() && !cond_const {
                    // 非常量条件才发射判断（while cond { } —— cond 可省）
                    self.visit_expr(cond.as_ref().unwrap(), out);
                    self.emit_op(out, Opcode::If);
                    self.stack_size_mgr.dec(1);
                    case_goto_end_pos = self.emit_placeholder(out);
                }
                if eliminate { // 常量假：体永不执行，整环消除（break/continue 无可达）
                    self.stmt_terminates = false;
                    self.pop_scope();
                    return;
                }
                // saw_break 按 while 配对保存/恢复：嵌套循环里的 break 只算最内层的
                let saved_saw_break = self.saw_break;
                self.saw_break = false;
                self.visit_body_as_block(prog, out);
                let body_term = self.stmt_terminates;
                let body_saw_break = self.saw_break;
                self.saw_break = saved_saw_break;
                if !body_term {
                    // 体终止（return/break/continue 收尾）则回跳是死代码
                    self.emit_op(out, Opcode::GoTo);
                    let start = self.scope_stack[ws].start_index;
                    self.emit_index(out, start);
                }
                let breaks: Vec<i32> = self.scope_stack[ws].break_indices.clone();
                for pos in breaks {
                    self.patch_index(out, pos, self.code_size(out));
                }
                let continues: Vec<i32> = self.scope_stack[ws].continue_indices.clone();
                let start = self.scope_stack[ws].start_index;
                for pos in continues {
                    self.patch_index(out, pos, start);
                }
                // [偏离参考实现 4] 条件可省。参考实现这里无条件回填
                // case_goto_end_pos，无条件 while 时它会写成 code[0] = len(code)，
                // 把第一条指令改成跳转目标。
                if case_goto_end_pos >= 0 {
                    let end = self.code_size(out);
                    self.patch_index(out, case_goto_end_pos, end);
                }
                // while 的终止性：无条件（含折叠为真的常量条件，OQ-2）且体不含
                // 本层 break 的真死循环才永不退出。
                self.stmt_terminates =
                    (cond.is_none() || truth == Some(true)) && !body_saw_break;
                self.pop_scope();
            }
            Stmt::Assign { left, right, .. } => {
                if let Expr::Ident(_, name) = left.as_ref() {
                    // 赋值左端的裸标识符要压【槽位】而不是值，否则 Assign 无处可存。
                    let idx = self.ident_slot(out, name);
                    self.emit_op(out, Opcode::PushId);
                    self.emit_index(out, idx);
                    self.stack_size_mgr.inc(1);
                } else {
                    // 可能是使用者设计的数组元素引用、对象成员引用等。压入值。
                    self.visit_expr(left, out);
                }
                self.visit_expr(right, out);
                self.emit_op(out, Opcode::Assign);
                self.stack_size_mgr.dec(2);
            }
            Stmt::CompoundAssign { left, right, op, .. } => {
                // OQ-14：左值只求值一次。ref + Load + rhs + Op + Assign。
                if let Expr::Ident(_, name) = left.as_ref() {
                    let idx = self.ident_slot(out, name);
                    self.emit_op(out, Opcode::PushId);
                    self.emit_index(out, idx);
                    self.stack_size_mgr.inc(1);
                } else {
                    self.visit_expr(left, out);
                }
                self.emit_op(out, Opcode::Load);
                self.stack_size_mgr.inc(1);
                self.visit_expr(right, out);
                self.emit_op(out, compound_assign_opcode(*op));
                self.stack_size_mgr.dec(1);
                self.emit_op(out, Opcode::Assign);
                self.stack_size_mgr.dec(2);
            }
            Stmt::For { line, kind, init, cond, step, ident, expr, prog } => {
                self.visit_for_stmt(*line, *kind, init, cond, step, ident, expr, prog, out);
            }
            Stmt::Break(line) => {
                // 找最内层 WhileScope。途中先撞到 defer 载荷边界 = 目标循环在
                // 载荷外：载荷在退出点才执行，break 从收尾代码里跳回主流程是
                // 灾难语义，禁。
                let mut wi: Option<usize> = None;
                for i in (0..self.scope_stack.len()).rev() {
                    let sc = &self.scope_stack[i];
                    if sc.kind == ScopeKind::While {
                        wi = Some(i);
                        break;
                    }
                    if sc.is_defer_payload {
                        self.error(*line, "\"break\" cannot cross a defer statement. ");
                        return;
                    }
                }
                let Some(ws) = wi else {
                    self.error(*line, "cannot use \"break\" outside of a loop. ");
                    return;
                };
                // 结算 break 越过的所有块：从最内层到循环体块（不含 WhileScope
                // 本身、不含循环外的任何 scope）。运行时 break 直接跳循环尾，
                // 这些块的正常块尾拼接不会执行到，必须在跳转前就地结算。
                for i in ((ws + 1)..self.scope_stack.len()).rev() {
                    if self.scope_stack[i].kind == ScopeKind::Block {
                        self.splice_defers(i, out);
                    }
                }
                self.emit_op(out, Opcode::GoTo);
                let pos = self.emit_placeholder(out);
                self.scope_stack[ws].break_indices.push(pos);
                self.saw_break = true; // 告知最内层 while：本层有 break（死循环判定用）
                self.stmt_terminates = true;
            }
            Stmt::Continue(line) => {
                // 同 break：continue 也退出循环体块，体块的 defer 必须先结算。
                let mut wi: Option<usize> = None;
                for i in (0..self.scope_stack.len()).rev() {
                    let sc = &self.scope_stack[i];
                    if sc.kind == ScopeKind::While {
                        wi = Some(i);
                        break;
                    }
                    if sc.is_defer_payload {
                        self.error(*line, "\"continue\" cannot cross a defer statement. ");
                        return;
                    }
                }
                let Some(ws) = wi else {
                    self.error(*line, "cannot use \"continue\" outside of a loop. ");
                    return;
                };
                for i in ((ws + 1)..self.scope_stack.len()).rev() {
                    if self.scope_stack[i].kind == ScopeKind::Block {
                        self.splice_defers(i, out);
                    }
                }
                self.emit_op(out, Opcode::GoTo);
                let pos = self.emit_placeholder(out);
                self.scope_stack[ws].continue_indices.push(pos);
                self.stmt_terminates = true;
            }
            Stmt::Defer { line, stmt } => {
                let Some(bs) = self.top_block_scope() else { return };
                // 纯编译期登记，defer 语句位置零指令。载荷在退出点才编译（每个
                // 退出点各编译一次——If/GoTo 操作数是绝对下标，编译一次再拷贝
                // 会破坏跳转目标）。
                let d = Deferred {
                    stmt: stmt.as_deref().cloned(),
                    line: *line,
                    order_baseline: self.decl_counter,
                };
                self.scope_stack[bs].defers.push(d);
            }
        }
    }

    // ---------------- 表达式遍历 ----------------

    fn visit_expr(&mut self, e: &Expr, out: &mut Program) {
        self.cur_line = e.line();
        match e {
            Expr::Err(_) => {} // 失败路径的裸节点：不产出指令
            Expr::Null(_) => {
                self.emit_op(out, Opcode::PushNull);
                self.stack_size_mgr.inc(1);
            }
            Expr::Bool(_, v) => {
                self.emit_op(out, if *v { Opcode::PushTrue } else { Opcode::PushFalse });
                self.stack_size_mgr.inc(1);
            }
            Expr::Int(_, v) => {
                self.emit_op(out, Opcode::PushInt);
                let idx = self.const_index_i64(&mut out.int_consts, *v);
                self.emit_index(out, idx);
                self.stack_size_mgr.inc(1);
            }
            Expr::Float(_, v) => {
                self.emit_op(out, Opcode::PushFloat);
                let idx = self.const_index_f64(&mut out.float_consts, *v);
                self.emit_index(out, idx);
                self.stack_size_mgr.inc(1);
            }
            Expr::Str(_, v) => {
                self.emit_op(out, Opcode::PushString);
                let idx = self.const_index_str(&mut out.string_consts, v);
                self.emit_index(out, idx);
                self.stack_size_mgr.inc(1);
            }
            Expr::BinArr(_, v) => {
                self.emit_op(out, Opcode::PushBinArr);
                let idx = self.const_index_bytes(&mut out.binarr_consts, v);
                self.emit_index(out, idx);
                self.stack_size_mgr.inc(1);
            }
            Expr::Ident(_, name) => {
                let idx = self.ident_slot(out, name);
                self.emit_op(out, Opcode::PushValue); // 压的是变量的【值】；要槽位请用 PushId
                self.emit_index(out, idx);
                self.stack_size_mgr.inc(1);
            }
            Expr::Argc(_) => {
                self.emit_op(out, Opcode::ArgNum);
                self.stack_size_mgr.inc(1);
            }
            Expr::Args { key_expr, .. } => {
                if let Some(k) = key_expr {
                    self.visit_expr(k, out);
                }
                self.emit_op(out, Opcode::GetArg); // 弹下标、压结果，栈大小不变
            }
            Expr::UnaryOp { op, expr, .. } => {
                self.visit_expr(expr, out);
                match op {
                    TokenType::Not => self.emit_op(out, Opcode::Not),
                    TokenType::Sub => self.emit_op(out, Opcode::Minus),
                    _ => {}
                }
                // 一元指令：弹 1 压 1，栈大小不变
            }
            Expr::BinaryOp { op, left, right, .. } => {
                match op {
                    TokenType::Or => {
                        self.visit_or_expr(left, right, out);
                        return;
                    }
                    TokenType::And => {
                        self.visit_and_expr(left, right, out);
                        return;
                    }
                    _ => {}
                }
                self.visit_expr(left, out);
                self.visit_expr(right, out);
                self.emit_op(out, binary_opcode(*op));
                self.stack_size_mgr.dec(1); // 弹 2 压 1
            }
            Expr::Call { callee, args, .. } => {
                self.visit_expr(callee, out);
                for a in args {
                    self.visit_expr(a, out);
                }
                self.emit_op(out, Opcode::Call);
                self.emit_index(out, args.len() as i32);
                self.stack_size_mgr.dec(args.len() as i32); // callee + args 换成 1 个返回值
            }
            Expr::At { container, key_exprs, .. } => {
                self.visit_expr(container, out);
                for k in key_exprs {
                    self.visit_expr(k, out);
                }
                self.emit_op(out, Opcode::At);
                self.emit_index(out, key_exprs.len() as i32);
                self.stack_size_mgr.dec(key_exprs.len() as i32);
            }
            Expr::CustomOpcode { line, opcode_name, args, .. } => {
                let info = self.custom_opcodes.as_ref().and_then(|c| c.find(opcode_name)).copied();
                let Some(info) = info else {
                    self.error(*line, &format!("undefined custom opcode \"{}\". ", opcode_name));
                    return;
                };
                if !info.is_var_arg && info.arg_num != args.len() as i32 {
                    self.error(
                        *line,
                        &format!(
                            "custom opcode \"{}\" expected {} args, but got {}. ",
                            opcode_name, info.arg_num, args.len()
                        ),
                    );
                }
                for a in args {
                    self.visit_expr(a, out);
                }
                self.emit_op_raw(out, info.opcode);
                if info.is_var_arg {
                    self.emit_index(out, args.len() as i32);
                }
                // 自定义指令没有 callee 入栈，结果仍占 1 格 => dec(参数个数 - 1)
                self.stack_size_mgr.dec(args.len() as i32 - 1);
            }
            Expr::Member { line, container, name } => {
                // 两种降级都委托已有的 At 路径，顺序不能反。用栈上临时节点走
                // visit_expr，不消费原 AST（defer 载荷会重编译同一棵树）。
                match self.member_access.mode {
                    MemberAccessMode::Subscript => {
                        let key = Expr::Str(*line, name.clone());
                        self.visit_expr(container, out);
                        self.visit_expr(&key, out);
                    }
                    MemberAccessMode::Prefix => {
                        let ident = Expr::Ident(
                            *line,
                            format!("{}{}", self.member_access.prefix, name),
                        );
                        self.visit_expr(&ident, out);
                        self.visit_expr(container, out);
                    }
                }
                self.emit_op(out, Opcode::At);
                self.emit_index(out, 1);
                self.stack_size_mgr.dec(1); // container + 1 key 换成 1 个结果
            }
        }
    }

    fn emit_op_raw(&self, out: &mut Program, op: i32) {
        out.opcodes.push(op);
    }

    /// 短路或：任一侧为真就 PushTrue，两条路径都在栈上留下恰好 1 个结果。
    fn visit_or_expr(&mut self, left: &Expr, right: &Expr, out: &mut Program) {
        self.visit_expr(left, out);
        self.emit_op(out, Opcode::If);
        self.stack_size_mgr.dec(1);
        let first_if_pos = self.emit_placeholder(out);
        let mut depth_at_if_target = self.stack_size_mgr.size; // If 已弹掉条件 = 汇合点深度
        self.emit_op(out, Opcode::PushTrue);
        self.stack_size_mgr.inc(1);
        self.emit_op(out, Opcode::GoTo);
        let goto_end1 = self.emit_placeholder(out);
        self.patch_index(out, first_if_pos, self.code_size(out));
        self.stack_size_mgr.converge(depth_at_if_target); // 后面接的是「左侧为假」这条路径

        self.visit_expr(right, out);
        self.emit_op(out, Opcode::If);
        self.stack_size_mgr.dec(1);
        let second_if_pos = self.emit_placeholder(out);
        depth_at_if_target = self.stack_size_mgr.size;
        self.emit_op(out, Opcode::PushTrue);
        self.stack_size_mgr.inc(1);
        self.emit_op(out, Opcode::GoTo);
        let goto_end2 = self.emit_placeholder(out);
        self.patch_index(out, second_if_pos, self.code_size(out));
        self.stack_size_mgr.converge(depth_at_if_target);

        self.emit_op(out, Opcode::PushFalse); // 两侧都不成立
        self.stack_size_mgr.inc(1);
        let e1 = self.code_size(out);
        self.patch_index(out, goto_end1, e1);
        self.patch_index(out, goto_end2, e1);
    }

    fn visit_and_expr(&mut self, left: &Expr, right: &Expr, out: &mut Program) {
        self.visit_expr(left, out);
        self.emit_op(out, Opcode::If);
        self.stack_size_mgr.dec(1);
        let first_if_pos = self.emit_placeholder(out);
        self.visit_expr(right, out);
        self.emit_op(out, Opcode::If);
        self.stack_size_mgr.dec(1);
        let second_if_pos = self.emit_placeholder(out);
        let depth_at_if_target = self.stack_size_mgr.size; // 两侧都为真才落到这里
        self.emit_op(out, Opcode::PushTrue);
        self.stack_size_mgr.inc(1);
        self.emit_op(out, Opcode::GoTo);
        let goto_end = self.emit_placeholder(out);
        self.patch_index(out, first_if_pos, self.code_size(out));
        self.patch_index(out, second_if_pos, self.code_size(out));
        self.stack_size_mgr.converge(depth_at_if_target);
        self.emit_op(out, Opcode::PushFalse);
        self.stack_size_mgr.inc(1);
        let e = self.code_size(out);
        self.patch_index(out, goto_end, e);
    }

    // ---------------- 小工具 ----------------

    /// 标识符 → 变量槽位索引。没声明过就当作外部变量，登记到文件作用域。
    /// `PushValue` / `PushId` 共用这一处查找；拼接 defer 载荷时
    /// （`defer_order_floor >= 0`）走冻结名字绑定（`resolve_at_splice`）。
    fn ident_slot(&mut self, out: &mut Program, name: &str) -> i32 {
        let host = if self.defer_order_floor >= 0 {
            self.resolve_at_splice(name)
        } else {
            self.find_ident_host(name)
        };
        if let Some(host) = host {
            return self.scope_stack[host].id_map[name];
        }
        let idx = self.var_alloc.new_unique_var(name);
        self.declare_exported(out, name, idx, true);
        self.file_scope().id_map[name]
    }

    /// 登记一个会进 `Program.exports` 的变量（索引来自 `new_unique_var`，不回收）。
    ///
    /// 隐式导出（从未声明的宿主变量）记序号 -1：豁免 defer 冻结绑定检查——
    /// 它不是本地槽位，是宿主变量。
    fn declare_exported(&mut self, out: &mut Program, name: &str, idx: i32, implicit_export: bool) {
        self.file_scope().id_map.insert(name.to_string(), idx);
        let order = if implicit_export { -1 } else { self.next_decl_order() };
        self.file_scope().id_order.insert(name.to_string(), order);
        out.exports.insert(name.to_string(), idx);
    }

    /// 块内声明：登记名字与声明序号（`decl_counter` 全局递增，跨 scope 可比）。
    fn declare_local(&mut self, bs: usize, name: &str, idx: i32) {
        self.scope_stack[bs].id_map.insert(name.to_string(), idx);
        let order = self.next_decl_order();
        self.scope_stack[bs].id_order.insert(name.to_string(), order);
    }

    fn next_decl_order(&mut self) -> i32 {
        let order = self.decl_counter;
        self.decl_counter += 1;
        order
    }

    /// 块 / if 分支 / 循环体在 AST 里都是裸 `Prog`（没有 BlockStmt 包着），
    /// 这里补一层 BlockScope，让内部 let 的变量在离开时被回收。
    fn visit_body_as_block(&mut self, p: &Prog, out: &mut Program) {
        self.push_block_scope();
        let bs = self.scope_stack.len() - 1;
        self.visit_prog(p, out);
        // 块尾结算（if 分支 / 循环体同普通块）。体以终止语句结尾时这里不可达，
        // 跳过——出口结算（return / break / continue）已就地拼过副本。
        if !self.stmt_terminates {
            self.splice_defers(bs, out);
        }
        self.scope_stack[bs].defers.clear(); // 最终结算
        let idxs: Vec<i32> = self.scope_stack[bs].id_map.values().copied().collect();
        self.pop_scope();
        for idx in idxs {
            self.var_alloc.free_var(idx);
        }
    }

    /// OQ-2 的 if 折叠辅助：访问一个分支体并结算终止性累计量，返回该体是否
    /// 终止。对齐 C++ onVisitIfStmt 里的 visit_branch lambda。
    fn visit_if_branch(
        &mut self,
        p: &Prog,
        out: &mut Program,
        all_bodies_terminate: &mut bool,
        any_body_emitted: &mut bool,
    ) -> bool {
        self.visit_body_as_block(p, out);
        let t = self.stmt_terminates;
        *all_bodies_terminate = *all_bodies_terminate && t;
        *any_body_emitted = true;
        t
    }

    /// OQ-2 的 if 折叠辅助：回填上一个「条件为假」占位到当前位置。对齐 C++
    /// onVisitIfStmt 里的 close_pending_false lambda。
    fn close_pending_false(&mut self, out: &mut Program, pending_false: &mut i32) {
        if *pending_false >= 0 {
            let end = self.code_size(out);
            self.patch_index(out, *pending_false, end);
            *pending_false = -1;
        }
    }
}

/// 二元运算符 → 指令。注意二元 `-` 是 `Sub` 而不是 `Minus`。
fn compound_assign_opcode(op: TokenType) -> Opcode {
    match op {
        TokenType::AddAssign => Opcode::Add, TokenType::SubAssign => Opcode::Sub,
        TokenType::MulAssign => Opcode::Mul, TokenType::DivAssign => Opcode::Div,
        TokenType::ModAssign => Opcode::Mod, TokenType::IDivAssign => Opcode::IDiv,
        TokenType::PowAssign => Opcode::Pow, _ => Opcode::Pop,
    }
}

fn binary_opcode(op: TokenType) -> Opcode {
    match op {
        TokenType::EQ => Opcode::EQ,
        TokenType::NE => Opcode::NE,
        TokenType::LT => Opcode::LT,
        TokenType::LE => Opcode::LE,
        TokenType::GT => Opcode::GT,
        TokenType::GE => Opcode::GE,
        TokenType::Add => Opcode::Add,
        TokenType::Sub => Opcode::Sub,
        TokenType::Mul => Opcode::Mul,
        TokenType::Div => Opcode::Div,
        TokenType::IDiv => Opcode::IDiv,
        TokenType::Mod => Opcode::Mod,
        TokenType::Pow => Opcode::Pow,
        _ => Opcode::Pop, // 到不了：parser 只会用上面这些 op 构造 BinaryOpExpr
    }
}
