package stope

import (
	"sort"
	"strconv"
)

// 编译器：把 AST 编译成 Program（指令流 + 常量池 + 变量表）—— 端口 cpp/src/compiler.cpp。
//
// 【PushValue 与 PushId 的分工】PushId 压的是槽位引用（左值），只有两处产生：
// 「有赋值的 let」左侧、Assign 左端是裸标识符时。其余读变量一律 PushValue（压值）。
//
// 【遍历骨架】与 C++ 的 ASTVisitor + visitMap 对齐：visit() 按 NodeType 分派，
// 语义动作全在 visitXxx 里；需要发指令的整段重写，其余按源码顺序递归子节点。
// curLine 由 visit() 维护，没有专属行号的错误就用它。

// ---------------- 作用域 ----------------

// Scope 作用域接口。
type Scope interface{ isScope() }

// BlockScope 名字作用域：标识符 → 变量总表中的索引。
//
// IdOrder：名字 → 声明序号（Compiler.declCounter 的全局值，跨 scope 可比）。
// defer 的「冻结名字绑定」靠它判定：载荷解析到的本地名字若序号晚于 defer 语句处
// 的基线，视为不可见——不被捕获，按隐式导出宿主变量处理（OQ-8）。隐式导出
// （从未声明的宿主变量）记 -1，豁免检查。
//
// Defers：defer 语句在本 scope 的登记（载荷节点、defer 行号、登记时的声明序号
// 基线）。退出点（块尾 / break / continue / return）由 Compiler 逆序拼接 ——
// 运行时没有 defer 栈，顺序在编译期物化。
//
// IsDeferPayload：该 scope 是否为 defer 载荷的隐式作用域。break / continue /
// return 不得跨越它（break/continue 的目标循环在载荷外 → 报错；return 在
// 载荷内一律报错）。
type BlockScope struct {
	IdMap          map[string]int
	IdOrder        map[string]int
	Defers         []deferredEntry
	IsDeferPayload bool
}

// deferredEntry 一个 defer 登记：载荷、defer 行号、登记时的声明序号基线。
type deferredEntry struct {
	stmt          Node
	line          int
	orderBaseline int
}

func (*BlockScope) isScope() {}

// NewBlockScope 构造。
func NewBlockScope() *BlockScope {
	return &BlockScope{IdMap: make(map[string]int), IdOrder: make(map[string]int)}
}

// FileScope 文件作用域。export 与「未声明就使用的标识符」都落到这里。
type FileScope struct{ BlockScope }

// WhileScope 循环作用域：不参与名字查找（findIdentHost 只认 BlockScope）。
type WhileScope struct {
	StartIndex      int   // continue 跳回这里（while）/ step 起点（for）
	BreakIndices    []int // 待回填的 break 跳转目标（code 中的操作数位置）
	ContinueIndices []int // 待回填的 continue 跳转目标（OQ-13：while→循环头，for→step/next）
	ExitCleanup     []int // 整环清理字节码片段（OQ-13：__iter:delete），break/return 时拼接
}

func (*WhileScope) isScope() {}

// ---------------- 最小堆：变量索引回收 ----------------

type minHeap struct{ data []int }

func (h *minHeap) isEmpty() bool { return len(h.data) == 0 }

func (h *minHeap) push(v int) {
	h.data = append(h.data, v)
	i := len(h.data) - 1
	for i > 0 {
		parent := (i - 1) / 2
		if h.data[parent] <= h.data[i] {
			break
		}
		h.data[parent], h.data[i] = h.data[i], h.data[parent]
		i = parent
	}
}

func (h *minHeap) pop() int {
	top := h.data[0]
	last := len(h.data) - 1
	h.data[0] = h.data[last]
	h.data = h.data[:last]
	i := 0
	for {
		l, r := 2*i+1, 2*i+2
		sm := i
		if l < len(h.data) && h.data[l] < h.data[sm] {
			sm = l
		}
		if r < len(h.data) && h.data[r] < h.data[sm] {
			sm = r
		}
		if sm == i {
			break
		}
		h.data[sm], h.data[i] = h.data[i], h.data[sm]
		i = sm
	}
	return top
}

func (h *minHeap) has(v int) bool {
	for _, x := range h.data {
		if x == v {
			return true
		}
	}
	return false
}

// VariableAllocator 变量分配器：所有变量统一编号；块结束时索引进入回收堆复用。
//
// NewUniqueVar 不参与回收 —— 它给 export 与「未声明就使用的标识符」用，
// 变量名非空正是 Program.Exports 的判据。
type VariableAllocator struct {
	Vars     []string
	recycled minHeap
}

func (va *VariableAllocator) num() int { return len(va.Vars) }

func (va *VariableAllocator) newVar() int {
	if !va.recycled.isEmpty() {
		idx := va.recycled.pop()
		va.Vars[idx] = ""
		return idx
	}
	i := len(va.Vars)
	va.Vars = append(va.Vars, "")
	return i
}

func (va *VariableAllocator) newUniqueVar(name string) int {
	i := len(va.Vars)
	va.Vars = append(va.Vars, name) // 不回收：导出变量必须一直占着一个位置
	return i
}

func (va *VariableAllocator) freeVar(idx int) {
	if va.recycled.has(idx) {
		return // 同一索引不重复回收
	}
	va.recycled.push(idx)
}

// StackSizeManager 只记「相对变化」，最大值最后落到 Program.RequiredStackSize。
type StackSizeManager struct {
	size    int
	maxSize int
}

func (m *StackSizeManager) inc(n int) {
	m.size += n
	if m.size > m.maxSize {
		m.maxSize = m.size
	}
}

func (m *StackSizeManager) dec(n int) { m.size -= n }

// converge 分支汇合：某条路径被 GoTo 送走以后，把 size 扳回到「从别处跳到这里」
// 时应有的深度，否则 if / 短路运算符会把容量算成各分支深度之和。
func (m *StackSizeManager) converge(depth int) { m.size = depth }

// ---------------- `.` 取成员的两种语法糖（OQ-11）----------------

// MemberAccessMode 降级模式：
//
//	MemberSubscript：a.m → a["m"]，即 At(a, String("m"))
//	MemberPrefix   ：a.m → __obj:at:m[a]，即 At(Ident("__obj:at:m"), a)
type MemberAccessMode int

const (
	MemberSubscript MemberAccessMode = iota
	MemberPrefix
)

// MemberAccessConfig `.` 的降级配置。
type MemberAccessConfig struct {
	Mode   MemberAccessMode
	Prefix string // Prefix 模式用的前缀，拼在成员名前；以冒号结尾
}

// DefaultMemberAccess 默认 Subscript / "__obj:at:"。
func DefaultMemberAccess() MemberAccessConfig {
	return MemberAccessConfig{Mode: MemberSubscript, Prefix: "__obj:at:"}
}

// IteratorConfig OQ-13：for-in 降级用的宿主函数前缀（与 memberAccess 对齐）。
type IteratorConfig struct {
	Prefix string
}

// DefaultIterator 默认前缀 "__iter:"。
func DefaultIterator() IteratorConfig {
	return IteratorConfig{Prefix: "__iter:"}
}

// ---------------- 编译器 ----------------

// Compiler Compiler(custom) → Compile 把 AST 写进一个 Program。
type Compiler struct {
	prog          *Program
	CustomOpcodes *CustomOpcodeConfig
	// MemberAccess `.` 的语法糖配置（默认 Subscript）。
	MemberAccess MemberAccessConfig
	// Iterator OQ-13 for-in 降级用的宿主函数前缀（默认 "__iter:"）。
	Iterator     IteratorConfig
	Errors       []string
	varAlloc     *VariableAllocator
	stackSizeMgr *StackSizeManager
	scopeStack   []Scope
	curLine      int
	// 声明序号：declareLocal / declareExported（非隐式）时递增，跨 scope 可比。
	// defer 的冻结名字绑定靠它判定「在 defer 之后才声明」。
	declCounter int
	// defer 载荷编译期状态：当前生效的声明序号基线（-1 = 不在拼接中）与
	// 载荷编译期报错（duplicate export）的归责行号（defer 语句行）。
	deferOrderFloor int
	deferErrLine    int
	// 死代码消除：终止语句之后的语句不再发射，defer 也不再登记。
	stmtTerminates bool
	// 最内层 while 体里有没有 break（死循环判定用），按 while 保存/恢复。
	sawBreak bool
}

// NewCompiler 构造。尾部可选参数 memberAccess：不传时用默认配置。
func NewCompiler(custom *CustomOpcodeConfig, memberAccess ...MemberAccessConfig) *Compiler {
	c := &Compiler{CustomOpcodes: custom, MemberAccess: DefaultMemberAccess(), Iterator: DefaultIterator(), curLine: -1}
	if len(memberAccess) > 0 {
		c.MemberAccess = memberAccess[0]
	}
	return c
}

// Reset 与 C++ 的 Compiler::Reset 一致：清错误、换自定义指令表、成员配置回默认。
// 尾部可选参数 memberAccess 同上。
func (c *Compiler) Reset(custom *CustomOpcodeConfig, memberAccess ...MemberAccessConfig) {
	c.Errors = nil
	c.CustomOpcodes = custom
	c.MemberAccess = DefaultMemberAccess()
	c.Iterator = DefaultIterator()
	if len(memberAccess) > 0 {
		c.MemberAccess = memberAccess[0]
	}
}

// 成员函数式设置：配置入口不随新配置项增长。
func (c *Compiler) SetMemberAccess(ma MemberAccessConfig)       { c.MemberAccess = ma }
func (c *Compiler) SetIteratorConfig(it IteratorConfig)         { c.Iterator = it }
func (c *Compiler) SetCustomOpcodes(custom *CustomOpcodeConfig) { c.CustomOpcodes = custom }

// Compile 编译 ast，结果直接写进 out。
//
// 有错误时返回 RError 并把 out 复原为空 —— 半成品 Program 跑不了。
//
// preExports：遍历 AST 之前先导出的标识符（宿主注入的全局）。每个名字按给定顺序占
// 一个「永不回收」的槽位；名字进了文件作用域，源码里再 export 同名、或顶层 let 同名，
// 都会报 duplicate。空名字与重名都是编译错误（行号记 0：这些名字不来自源码）。
func (c *Compiler) Compile(ast Node, out *Program, preExports []string) Result {
	c.resetCompile(out)
	c.exportPreExports(preExports)
	c.visit(ast)
	// 顶层 defer：程序尾结算。程序以终止语句（return / 死循环等）结尾时
	// 这里不可达（return 出口已在 visitReturnStmt 结算过），再拼就是
	// Return 之后的死代码——跳过；自然结束（fall-through）才需要这份结算。
	if !c.stmtTerminates {
		c.spliceDefers(&c.fileScope().BlockScope)
	}
	c.fileScope().Defers = nil
	if len(c.Errors) > 0 {
		c.prog.Clear()
		return RError
	}
	out.VariableNum = c.varAlloc.num()
	out.RequiredStackSize = c.stackSizeMgr.maxSize
	return RSuccess
}

func (c *Compiler) exportPreExports(names []string) {
	fs := c.fileScope()
	for _, n := range names {
		// 行号记 0：这些名字不来自源码，硬套 curLine（此刻是 -1）只会误导
		if n == "" {
			c.error(0, "empty name in pre-exports. ")
			continue
		}
		if _, ok := fs.IdMap[n]; ok {
			c.error(0, "duplicate export of \""+n+"\". ")
			continue
		}
		c.declareExported(n, c.varAlloc.newUniqueVar(n), false)
	}
}

func (c *Compiler) resetCompile(out *Program) {
	c.Errors = nil
	c.varAlloc = &VariableAllocator{}
	c.stackSizeMgr = &StackSizeManager{}
	c.scopeStack = nil
	c.curLine = -1
	c.declCounter = 0
	c.deferOrderFloor = -1
	c.deferErrLine = -1
	c.stmtTerminates = false
	c.sawBreak = false
	c.prog = out
	out.Clear()
	c.scopeStack = append(c.scopeStack,
		&FileScope{BlockScope{make(map[string]int), make(map[string]int), nil, false}})
}

// ---------------- 指令输出 ----------------

func (c *Compiler) codeSize() int { return len(c.prog.Opcodes) }

func (c *Compiler) emitOp(op Opcode) {
	c.prog.Opcodes = append(c.prog.Opcodes, int(op))
}

func (c *Compiler) emitIndex(idx int) {
	// 写一个操作数（索引 / 跳转目标）。超出 int16 要报错，否则回绕出来的跳转目标
	// 会把 VM 带飞。
	if idx < -32768 || idx > 32767 {
		c.error(c.curLine, "compile output too large: index exceeds int16. ")
		idx = 0
	}
	c.prog.Opcodes = append(c.prog.Opcodes, idx)
}

func (c *Compiler) emitPlaceholder() int {
	// 占位：先写 -1，回填时才知道目标。
	c.prog.Opcodes = append(c.prog.Opcodes, -1)
	return c.codeSize() - 1
}

func (c *Compiler) patchIndex(pos, target int) {
	if target < -32768 || target > 32767 {
		c.error(c.curLine, "compile output too large: jump target exceeds int16. ")
		target = 0
	}
	c.prog.Opcodes[pos] = target
}

// constIndex 常量入池：相同的值只存一份，返回索引。
func (c *Compiler) constIndex(pool []string, v string) int {
	for i, cur := range pool {
		if cur == v {
			return i
		}
	}
	c.prog.StringConsts = append(c.prog.StringConsts, v)
	return len(c.prog.StringConsts) - 1
}

func (c *Compiler) error(line int, msg string) {
	c.Errors = append(c.Errors, "line "+strconv.Itoa(line)+": "+msg)
}

// ---------------- 作用域 ----------------

func (c *Compiler) pushBlockScope() *BlockScope {
	s := NewBlockScope()
	c.scopeStack = append(c.scopeStack, s)
	return s
}

func (c *Compiler) pushWhileScope() *WhileScope {
	s := &WhileScope{}
	c.scopeStack = append(c.scopeStack, s)
	return s
}

func (c *Compiler) popScope() {
	c.scopeStack = c.scopeStack[:len(c.scopeStack)-1]
}

func (c *Compiler) topBlockScope() *BlockScope {
	// 由内向外找最近的名字作用域（FileScope 也算，它继承 BlockScope）。
	for i := len(c.scopeStack) - 1; i >= 0; i-- {
		switch s := c.scopeStack[i].(type) {
		case *FileScope:
			return &s.BlockScope
		case *BlockScope:
			return s
		}
	}
	return nil
}

func (c *Compiler) findIdentHost(name string) *BlockScope {
	for i := len(c.scopeStack) - 1; i >= 0; i-- {
		var bs *BlockScope
		switch s := c.scopeStack[i].(type) {
		case *FileScope:
			bs = &s.BlockScope
		case *BlockScope:
			bs = s
		}
		if bs != nil {
			if _, ok := bs.IdMap[name]; ok {
				return bs
			}
		}
	}
	return nil
}

func (c *Compiler) fileScope() *FileScope {
	return c.scopeStack[0].(*FileScope)
}

// findIdentHostFrozen 冻结名字绑定下的宿主查找（仅在拼接 defer 载荷时使用）。
//
// 最内层载荷根（栈中最靠内的 IsDeferPayload 块）以内是载荷自己的内部作用域，
// 名字解析不过滤；它以外才应用「defer 语句处可见」的基线 —— 跳过声明序号 >=
// floor 的本地名（那些在 defer 之后才声明，对载荷不可见）。
func (c *Compiler) findIdentHostFrozen(name string, floor int) *BlockScope {
	payloadIdx := -1
	for i := len(c.scopeStack) - 1; i >= 0; i-- {
		if bs, ok := c.scopeStack[i].(*BlockScope); ok && bs.IsDeferPayload {
			payloadIdx = i
			break
		}
	}
	for i := len(c.scopeStack) - 1; i >= 0; i-- {
		var bs *BlockScope
		switch s := c.scopeStack[i].(type) {
		case *FileScope:
			bs = &s.BlockScope
		case *BlockScope:
			bs = s
		}
		if bs == nil {
			continue
		}
		if _, ok := bs.IdMap[name]; !ok {
			continue
		}
		if i < payloadIdx { // 登记 scope 一侧：跳过 defer 之后才声明的（遮蔽）
			// 基线 = 登记时的 declCounter（= 下一个待分配序号），所以
			// 「order >= 基线」⟺ 在 defer 之后声明。
			if order, ok := bs.IdOrder[name]; ok && order >= 0 && order >= floor {
				continue
			}
		}
		return bs
	}
	return nil
}

// resolveAtSplice 拼接期间的名字解析（冻结绑定）。冻结查找命中 → 用冻结规则
// （名字→槽位按 defer 语句位置定）。未命中 → 不再查 now、不再报 declared
// after（OQ-8，2026-11-08 定夺：后文声明的本地名不被捕获，按隐式导出宿主变量
// 处理，同未声明名字的路径）。FileScope 已有同名（后文顶层 let / export 声明
// 的文件级变量）时无法再建同名宿主变量，报重复——行号归 defer 语句（冲突在
// defer 绑定符号时就已注定；若 defer 先于顶层声明结算，则由后文 declareLocal
// 报 duplicate declaration，两处报错互斥）。返回 FileScope：编译已失败，避免
// 连锁隐式导出。都空 → 返回 nil，调用方走隐式导出路径（新建宿主变量）。
// 与 cpp/src/compiler.cpp 的 resolveAtSplice 一致。
func (c *Compiler) resolveAtSplice(name string) *BlockScope {
	frozen := c.findIdentHostFrozen(name, c.deferOrderFloor)
	if frozen != nil {
		return frozen
	}
	fs := c.fileScope()
	if _, ok := fs.IdMap[name]; ok {
		c.error(c.deferErrLine, "duplicate export of \""+name+"\". ")
		return &fs.BlockScope // 编译已失败；返回宿主避免连锁隐式导出
	}
	return nil // 调用方走隐式导出路径（新建宿主变量）
}

// spliceDefers 退出点结算：逆序拼接 bs 登记的 defer 载荷（LIFO，后登记先执行）。
//
// ⚠ 不清空 bs.Defers：一个块可以有多个运行期出口（break / continue / return
// 各一处 + 块尾），每个出口都要拼一份自己的副本；只有块尾 / 程序尾的「最终结算」
// 由调用方在拼接后清空。某个载荷编译出错即停（错误去重：载荷在每个退出点重编译，
// 报一次就够）。
func (c *Compiler) spliceDefers(bs *BlockScope) {
	if len(bs.Defers) == 0 || len(c.Errors) > 0 {
		return
	}
	for k := len(bs.Defers) - 1; k >= 0; k-- {
		if len(c.Errors) > 0 {
			return
		}
		d := bs.Defers[k]
		savedFloor := c.deferOrderFloor
		savedLine := c.deferErrLine
		c.deferOrderFloor = d.orderBaseline
		c.deferErrLine = d.line
		// 载荷包一层隐式作用域并打标记：break/continue/return 的越界检查
		// 靠它识别「从收尾代码里跳回主流程」。
		ps := c.pushBlockScope()
		ps.IsDeferPayload = true
		c.visit(d.stmt)
		// 载荷 scope 自己的 defers（直接嵌套 defer defer X 落在这里）：
		// 触发点 = 载荷 scope 结束 = 同一退出点，就地拼接。
		c.spliceDefers(ps)
		c.popScope()
		for _, idx := range ps.IdMap {
			c.varAlloc.freeVar(idx)
		}
		c.deferOrderFloor = savedFloor
		c.deferErrLine = savedLine
	}
}

// ---------------- 遍历 ----------------

func (c *Compiler) visit(n Node) {
	if n == nil {
		return
	}
	c.curLine = n.Line()
	switch e := n.(type) {
	case *Prog:
		c.visitProg(e)
	case *ExprStmt:
		c.visitExprStmt(e)
	case *LetStmt:
		c.visitLetStmt(e)
	case *ReturnStmt:
		c.visitReturnStmt(e)
	case *ExportStmt:
		c.visitExportStmt(e)
	case *BlockStmt:
		c.visitBlockStmt(e)
	case *IfStmt:
		c.visitIfStmt(e)
	case *WhileStmt:
		c.visitWhileStmt(e)
	case *ForStmt:
		c.visitForStmt(e)
	case *AssignStmt:
		c.visitAssignStmt(e)
	case *CompoundAssignStmt:
		c.visitCompoundAssignStmt(e)
	case *BreakStmt:
		c.visitBreakStmt(e)
	case *ContinueStmt:
		c.visitContinueStmt(e)
	case *DeferStmt:
		c.visitDeferStmt(e)
	case *NullExpr:
		c.emitOp(OpPushNull)
		c.stackSizeMgr.inc(1)
	case *BoolExpr:
		if e.Value {
			c.emitOp(OpPushTrue)
		} else {
			c.emitOp(OpPushFalse)
		}
		c.stackSizeMgr.inc(1)
	case *IntExpr:
		c.emitOp(OpPushInt)
		c.emitIndex(c.strConstIndex(e.Value))
		c.stackSizeMgr.inc(1)
	case *FloatExpr:
		c.emitOp(OpPushFloat)
		c.emitIndex(c.fConstIndex(e.Value))
		c.stackSizeMgr.inc(1)
	case *StringExpr:
		c.emitOp(OpPushString)
		c.emitIndex(c.constIndex(c.prog.StringConsts, e.Value))
		c.stackSizeMgr.inc(1)
	case *BinArrExpr:
		c.emitOp(OpPushBinArr)
		c.emitIndex(c.bConstIndex(e.Value))
		c.stackSizeMgr.inc(1)
	case *IdentExpr:
		idx := c.identSlot(e.Ident)
		c.emitOp(OpPushValue) // 压的是变量的【值】；要槽位请用 PushId
		c.emitIndex(idx)
		c.stackSizeMgr.inc(1)
	case *ArgcExpr:
		c.emitOp(OpArgNum)
		c.stackSizeMgr.inc(1)
	case *ArgsExpr:
		c.visit(e.KeyExpr)
		c.emitOp(OpGetArg) // 弹下标、压结果，栈大小不变
	case *UnaryOpExpr:
		c.visit(e.Expr)
		if e.Op == TNot {
			c.emitOp(OpNot)
		} else if e.Op == TSub {
			c.emitOp(OpMinus)
		}
		// 一元指令：弹 1 压 1，栈大小不变
	case *BinaryOpExpr:
		if e.Op == TOr {
			c.visitOrExpr(e)
			return
		}
		if e.Op == TAnd {
			c.visitAndExpr(e)
			return
		}
		c.visit(e.LeftExpr)
		c.visit(e.RightExpr)
		c.emitOp(binaryOpcode(e.Op))
		c.stackSizeMgr.dec(1) // 弹 2 压 1
	case *CallExpr:
		c.visit(e.Callee)
		for _, a := range e.Args {
			c.visit(a)
		}
		c.emitOp(OpCall)
		c.emitIndex(len(e.Args))
		c.stackSizeMgr.dec(len(e.Args)) // callee + args 换成 1 个返回值
	case *AtExpr:
		c.visit(e.Container)
		for _, k := range e.KeyExprs {
			c.visit(k)
		}
		c.emitOp(OpAt)
		c.emitIndex(len(e.KeyExprs))
		c.stackSizeMgr.dec(len(e.KeyExprs))
	case *CustomOpcodeExpr:
		c.visitCustomOpcodeExpr(e)
	case *MemberExpr:
		// 两种降级都委托已有的 At 路径，顺序不能反。用临时节点走 visit，
		// 不消费原 AST（defer 载荷会重编译同一棵树）。
		if c.MemberAccess.Mode == MemberPrefix {
			ident := &IdentExpr{
				NodeBase: NodeBase{Line_: e.Line_},
				Ident:    c.MemberAccess.Prefix + e.Name,
			}
			c.visit(ident)
			c.visit(e.Container)
		} else {
			key := &StringExpr{NodeBase: NodeBase{Line_: e.Line_}, Value: e.Name}
			c.visit(e.Container)
			c.visit(key)
		}
		c.emitOp(OpAt)
		c.emitIndex(1)
		c.stackSizeMgr.dec(1) // container + 1 key 换成 1 个结果
	}
}

// ---------------- 语句 ----------------

func (c *Compiler) visitProg(p *Prog) {
	// 语句序列：终止语句（return / break / continue / 死循环）之后的语句
	// 在语言语义下执行不到——不再发射，也不登记它们的 defer（死代码消除）。
	// 序列的终止性 = 最后一条已发射语句。
	terminated := false
	for _, s := range p.Stmts {
		if terminated {
			break
		}
		c.stmtTerminates = false // 每条语句先清零；终止语句的 visitor 置 true
		c.visit(s)
		terminated = c.stmtTerminates
	}
	c.stmtTerminates = terminated
}

func (c *Compiler) visitExprStmt(s *ExprStmt) {
	c.visit(s.Expr)
	c.emitOp(OpPop)
	c.stackSizeMgr.dec(1)
}

func (c *Compiler) visitLetStmt(s *LetStmt) {
	bs := c.topBlockScope()
	if bs == nil {
		return
	}
	if s.HasAssign {
		// let a = expr; —— 只有一个标识符
		if len(s.Idents) == 0 {
			return
		}
		name := s.Idents[0]
		if _, ok := bs.IdMap[name]; ok {
			c.error(s.Line_, "duplicate declaration of '"+name+"'. ")
			return
		}
		// 不要 visit 标识符本身（那会生成 PushValue 取值），这里是要绑定到新变量
		idx := c.varAlloc.newVar()
		c.declareLocal(bs, name, idx)
		c.emitOp(OpPushId)
		c.emitIndex(idx)
		c.stackSizeMgr.inc(1)
		c.visit(s.Expr)
		c.emitOp(OpAssign)
		c.stackSizeMgr.dec(2)
	} else {
		for _, nm := range s.Idents {
			if _, ok := bs.IdMap[nm]; ok {
				c.error(s.Line_, "duplicate declaration of '"+nm+"'. ")
				continue
			}
			c.declareLocal(bs, nm, c.varAlloc.newVar())
		}
	}
}

func (c *Compiler) visitReturnStmt(s *ReturnStmt) {
	// defer 边界：return 的终点是整个程序，在载荷内必然越界，一律报错。
	for _, sc := range c.scopeStack {
		if bs, ok := sc.(*BlockScope); ok && bs.IsDeferPayload {
			c.error(s.Line_, "\"return\" cannot be used in a defer statement. ")
			return
		}
	}
	// 顺序：先结算，再求返回值，最后 Return（结算 → PushValue → Return）。
	// 结算先于退出动作，与块退出一致——defer 可以影响返回值。
	for i := len(c.scopeStack) - 1; i >= 0; i-- {
		switch b := c.scopeStack[i].(type) {
		case *FileScope:
			c.spliceDefers(&b.BlockScope)
		case *BlockScope:
			c.spliceDefers(b)
		case *WhileScope:
			// OQ-13：整环清理挂在 WhileScope 这一层，按作用域由内向外结算——
			// 体块 defer 之后、外层 defer 之前，正好是 __iter:delete 的位置。
			c.spliceExitCleanup(b)
		}
	}
	for _, e := range s.Exprs {
		c.visit(e)
	}
	c.emitOp(OpReturn)
	c.emitIndex(len(s.Exprs))
	if len(s.Exprs) > c.prog.MaxReturnNum {
		c.prog.MaxReturnNum = len(s.Exprs)
	}
	c.stmtTerminates = true
	// Return 会让 VM 直接跳到 code 末尾，栈上的返回值不回收
}

func (c *Compiler) visitExportStmt(s *ExportStmt) {
	if len(c.scopeStack) > 1 {
		c.error(s.Line_, "\"export\" can only be used at top scope. ")
	}
	fs := c.fileScope()
	for _, name := range s.Idents {
		if _, ok := fs.IdMap[name]; ok {
			c.error(s.Line_, "duplicate export of \""+name+"\". ")
			continue
		}
		c.declareExported(name, c.varAlloc.newUniqueVar(name), false)
	}
}

func (c *Compiler) visitBlockStmt(s *BlockStmt) {
	bs := c.pushBlockScope()
	c.visit(s.Prog)
	// 块尾结算：本 scope 的 defer 在这里执行（LIFO）。块体以终止语句结尾时
	// 这里不可达（return 出口已结算、break/continue 出口就地结算过）——
	// 跳过，避免拼出不可达的副本。
	if !c.stmtTerminates {
		c.spliceDefers(bs)
	}
	bs.Defers = nil // 最终结算：途中出口（break/return）已各拼过副本
	c.popScope()
	for _, idx := range bs.IdMap {
		c.varAlloc.freeVar(idx) // 回收局部变量索引
	}
}

// constCondTruth OQ-2：条件是否为「解析期折叠后的字面量常量」；是则按语言
// 真值表给出静态真值（第二返回值）。truthy（expr_optim）是真值表的单一实现，
// 这里只补常量判断。与 cpp/src/compiler.cpp 的 constCondTruth 一致。
func constCondTruth(e Node) (isConst bool, truth bool) {
	if kindOf(e) == kNotConst {
		return false, false
	}
	return true, truthy(e)
}

func (c *Compiler) visitIfStmt(s *IfStmt) {
	if s.Cond == nil {
		return
	}
	// OQ-2（2026-11-09 落地）：字面量条件折叠。条件是常量字面量时按真值表
	// 静态判定——常量真只发该分支（零条件、零跳转指令），常量假整支消除
	// （体不访问，其中的 defer 不登记，与死代码消除一致）；链上遇到非常量
	// 条件才走普通发射路径，其后不再折（非常量打头时保守：嵌套折叠的收益
	// 不抵多路回填的复杂度）。常量真的分支体是链的最后一段发射——体走完
	// 就到链尾，不需要出口 GoTo。
	var gotoEndIndices []int
	pendingFalse := -1 // 上一个「条件为假」占位（-1 = 无）
	allBodiesTerminate := true
	anyBodyEmitted := false
	fallthroughResolved := false // 「一路为假」的落空路径被 else / 常量真接住
	chainEnded := false          // 常量真之后整条链不可达

	visitBranch := func(prog *Prog) bool {
		c.visitBodyAsBlock(prog)
		t := c.stmtTerminates
		allBodiesTerminate = allBodiesTerminate && t
		anyBodyEmitted = true
		return t
	}
	closePendingFalse := func() {
		if pendingFalse >= 0 {
			c.patchIndex(pendingFalse, c.codeSize())
			pendingFalse = -1
		}
	}

	isConst, truth := constCondTruth(s.Cond)
	if isConst {
		if truth { // 常量真：整条链只剩这一个分支体
			visitBranch(s.FirstProg)
			fallthroughResolved = true
			chainEnded = true
		}
		// 常量假：跳过，看 elifs / else
	} else { // 非常量：普通发射
		c.visit(s.Cond)
		c.emitOp(OpIf)
		c.stackSizeMgr.dec(1)
		pendingFalse = c.emitPlaceholder() // 条件为假时跳到这里
		if !visitBranch(s.FirstProg) {
			c.emitOp(OpGoTo)
			gotoEndIndices = append(gotoEndIndices, c.emitPlaceholder())
		}
	}
	for _, ei := range s.Elifs {
		if chainEnded || ei.Cond == nil {
			continue
		}
		if isConst, truth := constCondTruth(ei.Cond); isConst {
			if truth { // 常量真：之前的假路径在这里进体，链到此为止
				closePendingFalse()
				visitBranch(ei.Prog)
				fallthroughResolved = true
				chainEnded = true // 其后的 elif / else 不可达
			}
			// 常量假：跳过该分支（pendingFalse 留给下一个真分支 / else 回填）
			continue
		}
		closePendingFalse() // 假路径从上一个占位跳到本分支条件处
		c.visit(ei.Cond)
		c.emitOp(OpIf)
		c.stackSizeMgr.dec(1)
		pendingFalse = c.emitPlaceholder()
		if !visitBranch(ei.Prog) {
			c.emitOp(OpGoTo)
			gotoEndIndices = append(gotoEndIndices, c.emitPlaceholder())
		}
	}
	if !chainEnded && s.ElseProg != nil {
		closePendingFalse()
		visitBranch(s.ElseProg)
		fallthroughResolved = true
	}
	if pendingFalse >= 0 { // 链以非常量条件结尾且无 else：假路径跳到链尾
		c.patchIndex(pendingFalse, c.codeSize())
	}
	for _, pos := range gotoEndIndices {
		c.patchIndex(pos, c.codeSize())
	}
	// if 语句的终止性：所有可达分支体终止，且「一路为假」的落空路径被
	// else / 常量真接住——否则那条路径直接落到 if 之后，不算终止。
	c.stmtTerminates = anyBodyEmitted && allBodiesTerminate && fallthroughResolved
}

func (c *Compiler) visitWhileStmt(s *WhileStmt) {
	// OQ-2：常量条件折叠——常量真折叠为无条件循环（其后语句按真死循环
	// 消除），常量假整环消除（体不访问，其中的 defer 不登记）。
	truth := false
	condConst := false
	if s.Cond != nil {
		condConst, truth = constCondTruth(s.Cond)
	}
	eliminate := condConst && !truth

	ws := c.pushWhileScope()
	ws.StartIndex = c.codeSize() // continue 回到这里
	caseGotoEndPos := -1
	if s.Cond != nil && !condConst { // 非常量条件才发射判断
		c.visit(s.Cond)
		c.emitOp(OpIf)
		c.stackSizeMgr.dec(1)
		caseGotoEndPos = c.emitPlaceholder()
	}
	if eliminate { // 常量假：体永不执行，整环消除（break/continue 无可达）
		c.stmtTerminates = false
		c.popScope()
		return
	}
	// sawBreak 按 while 配对保存/恢复：嵌套循环里的 break 只算最内层的
	savedSawBreak := c.sawBreak
	c.sawBreak = false
	c.visitBodyAsBlock(s.Prog)
	bodyTerm := c.stmtTerminates
	bodySawBreak := c.sawBreak
	c.sawBreak = savedSawBreak
	if !bodyTerm { // 体终止（return/break/continue 收尾）则回跳是死代码
		c.emitOp(OpGoTo)
		c.emitIndex(ws.StartIndex)
	}
	for _, pos := range ws.BreakIndices {
		c.patchIndex(pos, c.codeSize())
	}
	for _, pos := range ws.ContinueIndices {
		c.patchIndex(pos, ws.StartIndex) // 普通 while 仍是循环头；产物不变
	}
	// 条件可省。无条件时必须跳过回填，否则会把第 0 条指令改成跳转目标。
	if caseGotoEndPos >= 0 {
		c.patchIndex(caseGotoEndPos, c.codeSize())
	}
	// while 的终止性：无条件（含折叠为真的常量条件，OQ-2）且体不含本层
	// break 的真死循环才永不退出。
	c.stmtTerminates = (s.Cond == nil || (condConst && truth)) && !bodySawBreak
	c.popScope()
}

func (c *Compiler) visitAssignStmt(s *AssignStmt) {
	if ie, ok := s.LeftExpr.(*IdentExpr); ok {
		// 赋值左端的裸标识符要压【槽位】而不是值，否则 Assign 无处可存。
		idx := c.identSlot(ie.Ident)
		c.emitOp(OpPushId)
		c.emitIndex(idx)
		c.stackSizeMgr.inc(1)
	} else {
		// 可能是使用者设计的数组元素引用、对象成员引用等。压入值。
		c.visit(s.LeftExpr)
	}
	c.visit(s.RightExpr)
	c.emitOp(OpAssign)
	c.stackSizeMgr.dec(2)
}

func (c *Compiler) visitCompoundAssignStmt(s *CompoundAssignStmt) {
	// OQ-14：左值只求值一次。ref + Load + rhs + Op + Assign。
	if id, ok := s.LeftExpr.(*IdentExpr); ok {
		idx := c.identSlot(id.Ident)
		c.emitOp(OpPushId)
		c.emitIndex(idx)
		c.stackSizeMgr.inc(1)
	} else {
		c.visit(s.LeftExpr)
	}
	c.emitOp(OpLoad)
	c.stackSizeMgr.inc(1)
	c.visit(s.RightExpr)
	c.emitOp(compoundAssignOpcode(s.Op))
	c.stackSizeMgr.dec(1)
	c.emitOp(OpAssign)
	c.stackSizeMgr.dec(2)
}

// ==================== OQ-13：for 语句降级 ====================

// emitPushedSlot 压入一个变量的【值】（PushValue）：宿主函数/实参都按值传。
func (c *Compiler) emitPushedSlot(idx int) {
	c.emitOp(OpPushValue)
	c.emitIndex(idx)
	c.stackSizeMgr.inc(1)
}

// emitHostCall 调用宿主函数：callee + n 个实参换成 1 个返回值，净弹 n 个。
func (c *Compiler) emitHostCall(callee int, args []int) {
	c.emitPushedSlot(callee)
	for _, arg := range args {
		c.emitPushedSlot(arg)
	}
	c.emitOp(OpCall)
	c.emitIndex(len(args))
	c.stackSizeMgr.dec(len(args))
}

// makeCleanupOps 构造整环清理片段（delete(iter) + Pop），栈效应净 0。
func makeCleanupOps(callee, iterIdx int) []int {
	return []int{
		int(OpPushValue), callee,
		int(OpPushValue), iterIdx,
		int(OpCall), 1,
		int(OpPop),
	}
}

// ensureImplicitExport 若名字未登记则作为隐式导出分配到文件作用域（不回收）。
func (c *Compiler) ensureImplicitExport(name string) int {
	fs := c.fileScope()
	if idx, ok := fs.IdMap[name]; ok {
		return idx
	}
	idx := c.varAlloc.newUniqueVar(name)
	c.declareExported(name, idx, true)
	return idx
}

// spliceExitCleanup 在退出点就地拼接 WhileScope 的整环清理字节码。
func (c *Compiler) spliceExitCleanup(ws *WhileScope) {
	c.prog.Opcodes = append(c.prog.Opcodes, ws.ExitCleanup...)
}

func (c *Compiler) visitForStmt(s *ForStmt) {
	ws := c.pushWhileScope()
	wrapper := c.pushBlockScope() // init / 迭代器槽的外层块
	iterIdx := -1
	create, atEnd, value, next, del := -1, -1, -1, -1, -1

	if s.Kind == ForIn {
		p := c.Iterator.Prefix
		create = c.ensureImplicitExport(p + "create")
		atEnd = c.ensureImplicitExport(p + "at_end")
		value = c.ensureImplicitExport(p + "value")
		next = c.ensureImplicitExport(p + "next")
		del = c.ensureImplicitExport(p + "delete")
		// 迭代器用内部槽：不进 IdMap，用户源码引用不到。
		iterIdx = c.varAlloc.newVar()
		// Assign 要的是 [ref, value]：先压迭代器槽的 ref，再让 create 结果落在栈顶。
		c.emitOp(OpPushId)
		c.emitIndex(iterIdx)
		c.stackSizeMgr.inc(1)
		c.emitHostCall(create, nil)
		c.emitOp(OpAssign)
		c.stackSizeMgr.dec(2)
		// 整环清理片段：正常结束 / break / return 三处拼接。
		ws.ExitCleanup = makeCleanupOps(del, iterIdx)
	} else if s.Init != nil {
		c.visit(s.Init)
	}

	ws.StartIndex = c.codeSize()
	condPos := -1
	if s.Kind == ForIn {
		c.emitHostCall(atEnd, []int{iterIdx})
		// at_end 为真 = 耗尽；If 是「假才跳」，故先取反再跳 loopEnd。
		c.emitOp(OpNot)
		c.emitOp(OpIf)
		c.stackSizeMgr.dec(1)
		condPos = c.emitPlaceholder()
	} else if s.Cond != nil {
		c.visit(s.Cond)
		c.emitOp(OpIf)
		c.stackSizeMgr.dec(1)
		condPos = c.emitPlaceholder()
	}

	savedSawBreak := c.sawBreak
	c.sawBreak = false
	if s.Kind == ForIn {
		// 循环变量绑在体块内：编译期一个槽，运行期每轮 Assign 覆盖。
		bs := c.pushBlockScope()
		varIdx := c.varAlloc.newVar()
		if _, dup := bs.IdMap[s.Ident]; dup {
			c.error(s.Line_, "duplicate declaration of '"+s.Ident+"'. ")
			c.varAlloc.freeVar(varIdx)
			varIdx = -1
		} else {
			c.declareLocal(bs, s.Ident, varIdx)
			c.emitOp(OpPushId)
			c.emitIndex(varIdx)
			c.stackSizeMgr.inc(1)
			c.emitHostCall(value, []int{iterIdx})
			c.emitOp(OpAssign)
			c.stackSizeMgr.dec(2)
		}
		c.visit(s.Prog)
		if !c.stmtTerminates {
			c.spliceDefers(bs)
		}
		bs.Defers = nil
		c.popScope()
		for _, idx := range bs.IdMap {
			c.varAlloc.freeVar(idx)
		}
	} else {
		c.visitBodyAsBlock(s.Prog)
	}
	bodyTerm := c.stmtTerminates
	bodySawBreak := c.sawBreak
	c.sawBreak = savedSawBreak

	// step / next 必须发射两种路径：正常落到循环尾，或 continue 跳进来。
	// 体终止但存在 continue 时也要发，否则 continue 会跳到空片段里。
	emitStep := !bodyTerm || len(ws.ContinueIndices) > 0
	stepStart := c.codeSize()
	if emitStep {
		if s.Kind == ForIn {
			c.emitHostCall(next, []int{iterIdx})
			c.emitOp(OpPop)
			c.stackSizeMgr.dec(1)
		} else if s.Step != nil {
			c.visit(s.Step)
		}
		c.emitOp(OpGoTo)
		c.emitIndex(ws.StartIndex)
	}
	for _, pos := range ws.ContinueIndices {
		if emitStep {
			c.patchIndex(pos, stepStart)
		} else {
			c.patchIndex(pos, ws.StartIndex)
		}
	}

	loopEnd := c.codeSize()
	c.prog.Opcodes = append(c.prog.Opcodes, ws.ExitCleanup...)
	for _, pos := range ws.BreakIndices {
		c.patchIndex(pos, loopEnd)
	}
	if condPos >= 0 {
		c.patchIndex(condPos, loopEnd)
	}

	// for-in 的 at_end 是可退出的条件，所以永不算死循环；三段式与 while 同。
	c.stmtTerminates = s.Kind == ForClassic && s.Cond == nil && !bodySawBreak
	c.popScope() // wrapper
	for _, idx := range wrapper.IdMap {
		c.varAlloc.freeVar(idx)
	}
	if iterIdx >= 0 {
		c.varAlloc.freeVar(iterIdx)
	}
	c.popScope() // WhileScope
}

func (c *Compiler) visitBreakStmt(s *BreakStmt) {
	// 找最内层 WhileScope。途中先撞到 defer 载荷边界 = 目标循环在载荷外：
	// 载荷在退出点才执行，break 从收尾代码里跳回主流程是灾难语义，禁。
	wi := -1
	for i := len(c.scopeStack) - 1; i >= 0; i-- {
		if _, ok := c.scopeStack[i].(*WhileScope); ok {
			wi = i
			break
		}
		if bs, ok := c.scopeStack[i].(*BlockScope); ok && bs.IsDeferPayload {
			c.error(s.Line_, "\"break\" cannot cross a defer statement. ")
			return
		}
	}
	if wi < 0 {
		c.error(s.Line_, "cannot use \"break\" outside of a loop. ")
		return
	}
	// 结算 break 越过的所有块：从最内层到循环体块（不含 WhileScope 本身、
	// 不含循环外的任何 scope）。运行时 break 直接跳循环尾，这些块的正常
	// 块尾拼接不会执行到，必须在跳转前就地结算。
	for i := len(c.scopeStack) - 1; i > wi; i-- {
		if bs, ok := c.scopeStack[i].(*BlockScope); ok {
			c.spliceDefers(bs)
		}
	}
	c.emitOp(OpGoTo)
	ws := c.scopeStack[wi].(*WhileScope)
	ws.BreakIndices = append(ws.BreakIndices, c.emitPlaceholder())
	c.sawBreak = true // 告知最内层 while：本层有 break（死循环判定用）
	c.stmtTerminates = true
}

func (c *Compiler) visitContinueStmt(s *ContinueStmt) {
	// 同 break：continue 也退出循环体块，体块的 defer 必须先结算。
	wi := -1
	for i := len(c.scopeStack) - 1; i >= 0; i-- {
		if _, ok := c.scopeStack[i].(*WhileScope); ok {
			wi = i
			break
		}
		if bs, ok := c.scopeStack[i].(*BlockScope); ok && bs.IsDeferPayload {
			c.error(s.Line_, "\"continue\" cannot cross a defer statement. ")
			return
		}
	}
	if wi < 0 {
		c.error(s.Line_, "cannot use \"continue\" outside of a loop. ")
		return
	}
	for i := len(c.scopeStack) - 1; i > wi; i-- {
		if bs, ok := c.scopeStack[i].(*BlockScope); ok {
			c.spliceDefers(bs)
		}
	}
	c.emitOp(OpGoTo)
	// OQ-13：目标由循环末尾回填（while → 循环头，for → step / next）。
	ws := c.scopeStack[wi].(*WhileScope)
	ws.ContinueIndices = append(ws.ContinueIndices, c.emitPlaceholder())
	c.stmtTerminates = true
}

func (c *Compiler) visitDeferStmt(s *DeferStmt) {
	bs := c.topBlockScope()
	if bs == nil {
		return // 不可能：FileScope 常驻栈底
	}
	// 纯编译期登记，defer 语句位置零指令。载荷在退出点才编译（每个退出点
	// 各编译一次——If/GoTo 操作数是绝对下标，编译一次再拷贝会破坏跳转目标）。
	// 死代码里的 defer 到不了这里：visitProg 在终止语句后停止访问。
	bs.Defers = append(bs.Defers, deferredEntry{s.Stmt, s.Line_, c.declCounter})
}

// ---------------- 表达式：短路 ----------------

func (c *Compiler) visitOrExpr(e *BinaryOpExpr) {
	// 短路或：任一侧为真就 PushTrue，两条路径都在栈上留下恰好 1 个结果。
	c.visit(e.LeftExpr)
	c.emitOp(OpIf)
	c.stackSizeMgr.dec(1)
	firstIfPos := c.emitPlaceholder()
	depthAtIfTarget := c.stackSizeMgr.size // If 已弹掉条件 = 汇合点深度
	c.emitOp(OpPushTrue)
	c.stackSizeMgr.inc(1)
	c.emitOp(OpGoTo)
	gotoEnd1 := c.emitPlaceholder()
	c.patchIndex(firstIfPos, c.codeSize())
	c.stackSizeMgr.converge(depthAtIfTarget) // 后面接的是「左侧为假」这条路径

	c.visit(e.RightExpr)
	c.emitOp(OpIf)
	c.stackSizeMgr.dec(1)
	secondIfPos := c.emitPlaceholder()
	depthAtIfTarget = c.stackSizeMgr.size
	c.emitOp(OpPushTrue)
	c.stackSizeMgr.inc(1)
	c.emitOp(OpGoTo)
	gotoEnd2 := c.emitPlaceholder()
	c.patchIndex(secondIfPos, c.codeSize())
	c.stackSizeMgr.converge(depthAtIfTarget)

	c.emitOp(OpPushFalse) // 两侧都不成立
	c.stackSizeMgr.inc(1)
	c.patchIndex(gotoEnd1, c.codeSize())
	c.patchIndex(gotoEnd2, c.codeSize())
}

func (c *Compiler) visitAndExpr(e *BinaryOpExpr) {
	c.visit(e.LeftExpr)
	c.emitOp(OpIf)
	c.stackSizeMgr.dec(1)
	firstIfPos := c.emitPlaceholder()
	c.visit(e.RightExpr)
	c.emitOp(OpIf)
	c.stackSizeMgr.dec(1)
	secondIfPos := c.emitPlaceholder()
	depthAtIfTarget := c.stackSizeMgr.size // 两侧都为真才落到这里
	c.emitOp(OpPushTrue)
	c.stackSizeMgr.inc(1)
	c.emitOp(OpGoTo)
	gotoEnd := c.emitPlaceholder()
	c.patchIndex(firstIfPos, c.codeSize())
	c.patchIndex(secondIfPos, c.codeSize())
	c.stackSizeMgr.converge(depthAtIfTarget)
	c.emitOp(OpPushFalse)
	c.stackSizeMgr.inc(1)
	c.patchIndex(gotoEnd, c.codeSize())
}

func (c *Compiler) visitCustomOpcodeExpr(e *CustomOpcodeExpr) {
	if c.CustomOpcodes == nil {
		c.error(e.Line_, "undefined custom opcode \""+e.OpcodeName+"\". ")
		return
	}
	info, ok := c.CustomOpcodes.Opcodes[e.OpcodeName]
	if !ok {
		c.error(e.Line_, "undefined custom opcode \""+e.OpcodeName+"\". ")
		return
	}
	isVarArg := info.ArgNum < 0 // 与 C++ 的 isVarArg 同一判据
	if !isVarArg && info.ArgNum != len(e.Args) {
		c.error(e.Line_, "custom opcode \""+e.OpcodeName+"\" expected "+
			strconv.Itoa(info.ArgNum)+" args, but got "+strconv.Itoa(len(e.Args))+". ")
	}
	for _, a := range e.Args {
		c.visit(a)
	}
	c.emitOp(Opcode(info.Opcode))
	if isVarArg {
		c.emitIndex(len(e.Args))
	}
	// 自定义指令没有 callee 入栈，结果仍占 1 格 => dec(参数个数 - 1)
	c.stackSizeMgr.dec(len(e.Args) - 1)
}

// ---------------- 小工具 ----------------

// identSlot 标识符 → 变量槽位索引。没声明过就当作外部变量，登记到文件作用域
// （名字非空正是 Program.Exports 的判据）。PushValue / PushId 共用这一处查找；
// 拼接 defer 载荷时走冻结名字绑定（resolveAtSplice）。
func (c *Compiler) identSlot(name string) int {
	var host *BlockScope
	if c.deferOrderFloor >= 0 {
		host = c.resolveAtSplice(name)
	} else {
		host = c.findIdentHost(name)
	}
	if host != nil {
		return host.IdMap[name]
	}
	c.declareExported(name, c.varAlloc.newUniqueVar(name), true)
	return c.fileScope().IdMap[name]
}

// declareExported 登记一个会进 Program.Exports 的变量。索引来自 newUniqueVar
// （不回收）。implicitExport：隐式导出（从未声明的宿主变量）记序号 -1，豁免
// defer 冻结绑定检查——它不是本地槽位，是宿主变量。
func (c *Compiler) declareExported(name string, idx int, implicitExport bool) {
	c.fileScope().IdMap[name] = idx
	if implicitExport {
		c.fileScope().IdOrder[name] = -1
	} else {
		c.fileScope().IdOrder[name] = c.declCounter
		c.declCounter++
	}
	c.prog.SetExport(name, idx)
}

// declareLocal 登记一个局部变量：名字只进块作用域（宿主看不到），声明序号取
// declCounter 的全局当前值。
func (c *Compiler) declareLocal(bs *BlockScope, name string, idx int) {
	bs.IdMap[name] = idx
	bs.IdOrder[name] = c.declCounter
	c.declCounter++
}

// visitBodyAsBlock 块 / if 分支 / 循环体在 AST 里都是裸 Prog（没有 BlockStmt 包着），
// 这里补一层 BlockScope，让内部 let 的变量在离开时被回收。
func (c *Compiler) visitBodyAsBlock(p *Prog) {
	bs := c.pushBlockScope()
	if p != nil {
		c.visit(p)
	}
	// 块尾结算（if 分支 / 循环体同普通块）。体以终止语句结尾时这里不可达，
	// 跳过——出口结算（return / break / continue）已就地拼过副本。
	if !c.stmtTerminates {
		c.spliceDefers(bs)
	}
	bs.Defers = nil // 最终结算
	c.popScope()
	for _, idx := range bs.IdMap {
		c.varAlloc.freeVar(idx)
	}
}

// ---------------- 常量池 ----------------

func (c *Compiler) strConstIndex(v int64) int {
	for i, cur := range c.prog.IntConsts {
		if cur == v {
			return i
		}
	}
	c.prog.IntConsts = append(c.prog.IntConsts, v)
	return len(c.prog.IntConsts) - 1
}

func (c *Compiler) fConstIndex(v float64) int {
	for i, cur := range c.prog.FloatConsts {
		if cur == v {
			return i
		}
	}
	c.prog.FloatConsts = append(c.prog.FloatConsts, v)
	return len(c.prog.FloatConsts) - 1
}

func (c *Compiler) bConstIndex(v []byte) int {
	for i, cur := range c.prog.BinarrConsts {
		if bytesEqual(cur, v) {
			return i
		}
	}
	cp := make([]byte, len(v))
	copy(cp, v)
	c.prog.BinarrConsts = append(c.prog.BinarrConsts, cp)
	return len(c.prog.BinarrConsts) - 1
}

func bytesEqual(a, b []byte) bool {
	if len(a) != len(b) {
		return false
	}
	for i := range a {
		if a[i] != b[i] {
			return false
		}
	}
	return true
}

func compoundAssignOpcode(op TokenType) Opcode {
	switch op {
	case TAddAssign:
		return OpAdd
	case TSubAssign:
		return OpSub
	case TMulAssign:
		return OpMul
	case TDivAssign:
		return OpDiv
	case TModAssign:
		return OpMod
	case TIDivAssign:
		return OpIDiv
	default:
		return OpPow
	}
}

func binaryOpcode(op TokenType) Opcode {
	// 二元运算符 → 指令。注意二元 - 是 Sub 而不是 Minus。
	switch op {
	case TEQ:
		return OpEQ
	case TNE:
		return OpNE
	case TLT:
		return OpLT
	case TLE:
		return OpLE
	case TGT:
		return OpGT
	case TGE:
		return OpGE
	case TAdd:
		return OpAdd
	case TSub:
		return OpSub
	case TMul:
		return OpMul
	case TDiv:
		return OpDiv
	case TIDiv:
		return OpIDiv
	case TMod:
		return OpMod
	case TPow:
		return OpPow
	}
	return OpPop // 到不了：parser 只会用上面这些 op 构造 BinaryOpExpr
}

// DumpProgram 「单行产物格式」（docs/zh-cn/compiler-test-plan.md §2.3）。
// 对应 C++ 的私有 dumpLine、GD 的 dump_program、nodejs 的 dumpProgram、
// Python tests/golden.py 的 dump_program —— 不进库，只在测试里用。
func DumpProgram(prog *Program, custom *CustomOpcodeConfig) string {
	hasArg := func(op int) bool {
		if op > int(OpLoad) {
			if custom == nil {
				return false
			}
			for _, info := range custom.Opcodes {
				if info.Opcode == op {
					return info.IsVarArg
				}
			}
			return false
		}
		if op <= int(OpPushTrue) {
			return false
		}
		if op <= int(OpAt) {
			return true
		}
		if op <= int(OpGE) {
			return false
		}
		if op <= int(OpGoTo) {
			return true
		}
		if op <= int(OpArgNum) {
			return false
		}
		if op <= int(OpReturn) {
			return true
		}
		return false // OpLoad 无操作数
	}

	out := "code["
	ops := prog.Opcodes
	i := 0
	for i < len(ops) {
		if i > 0 {
			out += " "
		}
		op := ops[i]
		i++
		if op > int(OpLoad) {
			out += "Opcode(" + strconv.Itoa(op) + ")"
		} else {
			out += OpcodeName[op]
		}
		if hasArg(op) && i < len(ops) {
			out += "(" + strconv.Itoa(ops[i]) + ")"
			i++
		}
	}
	out += "]"

	out += " vars=" + strconv.Itoa(prog.VariableNum)
	out += " stack=" + strconv.Itoa(prog.RequiredStackSize)
	out += " maxRet=" + strconv.Itoa(prog.MaxReturnNum)
	out += " ints=["
	for j, x := range prog.IntConsts {
		if j > 0 {
			out += ","
		}
		out += strconv.FormatInt(x, 10)
	}
	out += "]"
	out += " floats=["
	for j, x := range prog.FloatConsts {
		if j > 0 {
			out += ","
		}
		out += FmtG(x)
	}
	out += "]"
	out += " strs=["
	for j, s := range prog.StringConsts {
		if j > 0 {
			out += ","
		}
		out += Esc(s)
	}
	out += "]"
	out += " binarrs=["
	for j, b := range prog.BinarrConsts {
		if j > 0 {
			out += " "
		}
		out += "[" + FmtBytes(b) + "]"
	}
	out += "]"
	// C++ 的 exports 是 std::map：按名字排序打印（不是插入序）
	names := make([]string, len(prog.Exports))
	for j, e := range prog.Exports {
		names[j] = e.Name
	}
	sort.Strings(names)
	out += " exports=["
	for j, name := range names {
		if j > 0 {
			out += ","
		}
		idx, _ := prog.ExportOf(name)
		out += Esc(name) + ":" + strconv.Itoa(idx)
	}
	out += "]"
	return out
}
