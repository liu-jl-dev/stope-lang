#include <stope/compiler.hpp>

#include <stope/expr_optim.hpp>

#include <algorithm>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace Stope {

int VariableAllocator::newVar(const std::u16string& name) {
  if (!recycled.empty()) {
    std::pop_heap(recycled.begin(), recycled.end(), std::greater<int>());
    int idx = recycled.back();
    recycled.pop_back();
    vars[idx] = name;
    return idx;
  }
  vars.push_back(name);
  return static_cast<int>(vars.size()) - 1;
}

int VariableAllocator::newUniqueVar(const std::u16string& name) {
  vars.push_back(name);  // 不回收：导出变量必须一直占着一个位置
  return static_cast<int>(vars.size()) - 1;
}

void VariableAllocator::freeVar(int idx) {
  if (std::find(recycled.begin(), recycled.end(), idx) != recycled.end())
    return;  // 同一索引不会被重复回收（理论上不会发生，保险起见）
  recycled.push_back(idx);
  std::push_heap(recycled.begin(), recycled.end(), std::greater<int>());
}

Result Compiler::Compile(AST::Prog& ast, Program& out,
                         const std::vector<std::u16string>& preExports) {
  reset(out);
  exportPreExports(preExports);
  Visit(&ast);
  // 顶层 defer：程序尾结算。程序以终止语句（return / 死循环等）结尾时
  // 这里不可达（return 出口已在 onVisitReturnStmt 结算过），再拼就是
  // Return 之后的死代码——跳过；自然结束（fall-through）才需要这份结算。
  if (!stmtTerminates)
    spliceDefers(fileScope());
  fileScope()->defers.clear();
  if (!errors.empty()) {
    clearOutput();
    return Result::Error;
  }
  out.variableNum = varAlloc.num();
  out.requiredStackSize = stackSize.maxSize;
  return Result::Success;
}

// 预导出的名字走 newUniqueVar（不回收），并且先于源码里的任何变量分配 ——
// 这一步定了整个程序的槽位编号，所以顺序必须固定在 Visit 之前。
void Compiler::exportPreExports(const std::vector<std::u16string>& names) {
  FileScope* fs = fileScope();
  for (const auto& name : names) {
    // 行号记 0：这些名字不来自源码，硬套 curLine（此刻是 -1）只会误导。
    if (name.empty()) {
      error(0, "empty name in pre-exports. ");
      continue;
    }
    if (fs->idMap.find(name) != fs->idMap.end()) {
      error(0, "duplicate export of \"" + narrowAscii(name) + "\". ");
      continue;
    }
    declareExported(name, varAlloc.newUniqueVar(name));
  }
}

void Compiler::reset(Program& out) {
  errors.clear();
  varAlloc = VariableAllocator();
  stackSize = StackSizeManager();
  declCounter = 0;
  deferOrderFloor = -1;
  deferErrLine = -1;
  stmtTerminates = false;
  sawBreak = false;
  ownedScopes.clear();
  scopeStack.clear();
  curLine = -1;
  prog = &out;
  // customOpcodeConfig 由构造器决定，reset 不再覆盖它。
  clearOutput();
  auto* file = new FileScope();
  ownedScopes.emplace_back(file);
  scopeStack.push_back(file);
}

void Compiler::clearOutput() {
  prog->opcodes.clear();
  prog->intConsts.clear();
  prog->floatConsts.clear();
  prog->binArrConsts.clear();
  prog->stringConsts.clear();
  prog->exports.clear();
  prog->variableNum = 0;
  prog->maxReturnNum = 0;
  prog->requiredStackSize = 0;
}

int Compiler::codeSize() const {
  return static_cast<int>(prog->opcodes.size());
}

void Compiler::emitOp(Opcode op) {
  prog->opcodes.push_back(static_cast<short>(op));
}

void Compiler::emitIndex(int idx) {
  if (idx < INT16_MIN || idx > INT16_MAX) {
    error(curLine, "compile output too large: index exceeds int16. ");
    idx = 0;
  }
  prog->opcodes.push_back(static_cast<short>(idx));
}

int Compiler::emitPlaceholder() {
  prog->opcodes.push_back(-1);
  return codeSize() - 1;
}

void Compiler::patchIndex(int pos, int target) {
  if (target < INT16_MIN || target > INT16_MAX) {
    error(curLine, "compile output too large: jump target exceeds int16. ");
    target = 0;
  }
  prog->opcodes[pos] = static_cast<short>(target);
}

template <class T>
int Compiler::constIndex(std::vector<T>& pool, const T& v) {
  auto it = std::find(pool.begin(), pool.end(), v);
  if (it != pool.end())
    return static_cast<int>(it - pool.begin());
  pool.push_back(v);
  return static_cast<int>(pool.size()) - 1;
}

void Compiler::error(int line, const std::string& msg) {
  errors.push_back("line " + std::to_string(line) + ": " + msg);
}

template <class T>
T* Compiler::pushScope() {
  T* s = new T();
  ownedScopes.emplace_back(s);
  scopeStack.push_back(s);
  return s;
}

void Compiler::popScope() {
  scopeStack.pop_back();
}

BlockScope* Compiler::topBlockScope() {
  for (int i = static_cast<int>(scopeStack.size()) - 1; i >= 0; --i)
    if (scopeStack[i]->type == ScopeType::Block ||
        scopeStack[i]->type == ScopeType::File)
      return static_cast<BlockScope*>(scopeStack[i]);
  return nullptr;
}

BlockScope* Compiler::findIdentHost(const std::u16string& name) {
  for (int i = static_cast<int>(scopeStack.size()) - 1; i >= 0; --i) {
    Scope* s = scopeStack[i];
    if (s->type != ScopeType::Block && s->type != ScopeType::File)
      continue;
    BlockScope* bs = static_cast<BlockScope*>(s);
    if (bs->idMap.find(name) != bs->idMap.end())
      return bs;
  }
  return nullptr;
}

FileScope* Compiler::fileScope() {
  return static_cast<FileScope*>(scopeStack.front());
}

BlockScope* Compiler::findIdentHostFrozen(const std::u16string& name,
                                          int floor) {
  // 最内层载荷根：它以内（栈中更靠内）是载荷自己的内部作用域，
  // 名字解析不过滤；它以外才应用「defer 语句处可见」的基线。
  int payloadIdx = -1;
  for (int i = static_cast<int>(scopeStack.size()) - 1; i >= 0; --i) {
    Scope* s = scopeStack[i];
    if (s->type == ScopeType::Block &&
        static_cast<BlockScope*>(s)->isDeferPayload) {
      payloadIdx = i;
      break;
    }
  }
  for (int i = static_cast<int>(scopeStack.size()) - 1; i >= 0; --i) {
    Scope* s = scopeStack[i];
    if (s->type != ScopeType::Block && s->type != ScopeType::File)
      continue;
    BlockScope* bs = static_cast<BlockScope*>(s);
    if (bs->idMap.find(name) == bs->idMap.end())
      continue;
    if (i < payloadIdx) {  // 登记 scope 一侧：跳过 defer 之后才声明的（遮蔽）
      auto o = bs->idOrder.find(name);
      // 基线 = 登记时的 declCounter（= 下一个待分配序号），所以
      // 「order >= 基线」⟺ 在 defer 之后声明。
      if (o != bs->idOrder.end() && o->second >= 0 && o->second >= floor)
        continue;
    }
    return bs;
  }
  return nullptr;
}

BlockScope* Compiler::resolveAtSplice(const std::u16string& name) {
  BlockScope* frozen = findIdentHostFrozen(name, deferOrderFloor);
  if (frozen != nullptr)
    return frozen;
  // OQ-8（2026-11-08 定夺）：defer 绑定语句及其符号——后文声明的本地名
  // 不再报错、也不被捕获，按隐式导出宿主变量处理（同未声明名字的路径）。
  // FileScope 已有同名（后文顶层 let / export 声明的文件级变量）时无法再建
  // 同名宿主变量，报重复——行号归 defer 语句（冲突在 defer 绑定符号时就
  // 已注定；若 defer 先于顶层声明结算，则由后文 declareLocal 报 duplicate
  // declaration，两处报错互斥）。
  BlockScope* fs = fileScope();
  if (fs->idMap.find(name) != fs->idMap.end()) {
    error(deferErrLine, "duplicate export of \"" + narrowAscii(name) + "\". ");
    return fs;  // 编译已失败；返回宿主避免连锁隐式导出
  }
  return nullptr;  // 调用方走隐式导出路径（新建宿主变量）
}

void Compiler::spliceDefers(BlockScope* bs) {
  if (bs->defers.empty() || !errors.empty())
    return;  // 错误去重：载荷在每个退出点重编译，报一次就够
  // 逆序发射：后登记先执行（LIFO，与 Go / Swift 的直觉一致）。
  // ⚠ 不清空 bs->defers：一个块可以有多个运行期出口（break / continue /
  // return 各一处 + 块尾），每个出口都要拼一份自己的副本；只有块尾 /
  // 程序尾的「最终结算」由调用方在拼接后清空。
  for (size_t k = bs->defers.size(); k-- > 0;) {
    if (!errors.empty())
      return;  // 某个载荷编译出错即停，不再拼后续
    const BlockScope::Deferred& d = bs->defers[k];
    int savedFloor = deferOrderFloor;
    int savedLine = deferErrLine;
    deferOrderFloor = d.orderBaseline;
    deferErrLine = d.line;
    // 载荷包一层隐式作用域并打标记：break/continue/return 的越界检查
    // 靠它识别「从收尾代码里跳回主流程」。
    BlockScope* ps = pushScope<BlockScope>();
    ps->isDeferPayload = true;
    Visit(d.stmt);
    // 载荷 scope 自己的 defers（直接嵌套 defer defer X 落在这里）：
    // 触发点 = 载荷 scope 结束 = 同一退出点，就地拼接。
    spliceDefers(ps);
    popScope();
    for (auto& kv : ps->idMap)
      varAlloc.freeVar(kv.second);
    deferOrderFloor = savedFloor;
    deferErrLine = savedLine;
  }
}

void Compiler::onVisitProg(AST::Prog* prog) {
  // 语句序列：终止语句（return / break / continue / 死循环）之后的语句
  // 在语言语义下执行不到——不再发射，也不登记它们的 defer（死代码消除）。
  // 序列的终止性 = 最后一条已发射语句。
  bool terminated = false;
  for (auto& s : prog->stmts) {
    if (terminated)
      break;
    stmtTerminates = false;  // 每条语句先清零；终止语句的 visitor 置 true
    Visit((AST::Node*)s.get());
    terminated = stmtTerminates;
  }
  stmtTerminates = terminated;
}

void Compiler::onVisitExprStmt(AST::ExprStmt* s) {
  Visit(s->expr.get());
  emitOp(Opcode::Pop);
  stackSize.dec();
}

void Compiler::onVisitLetStmt(AST::LetStmt* s) {
  BlockScope* bs = topBlockScope();
  if (bs == nullptr)
    return;
  if (!s->hasAssign) {
    for (const auto& name : s->idents) {
      if (bs->idMap.find(name) != bs->idMap.end()) {
        error(s->line,
              "duplicate declaration of '" + narrowAscii(name) + "'. ");
        continue;
      }
      declareLocal(bs, name, varAlloc.newVar());
    }
    return;
  }
  if (s->idents.empty())
    return;
  // 一个标识符，赋值
  const std::u16string& name = s->idents[0];
  if (bs->idMap.find(name) != bs->idMap.end()) {
    error(s->line, "duplicate declaration of '" + narrowAscii(name) + "'. ");
    return;
  }
  // 不要 Visit 标识符本身（那会生成 PushId 取值），这里是要绑定到新变量
  int idx = varAlloc.newVar();
  declareLocal(bs, name, idx);
  emitOp(Opcode::PushId);
  emitIndex(idx);
  stackSize.inc();
  Visit(s->expr.get());
  emitOp(Opcode::Assign);
  stackSize.dec(2);
}

void Compiler::onVisitReturnStmt(AST::ReturnStmt* s) {
  // defer 边界：return 的终点是整个程序，在载荷内必然越界，一律报错。
  for (Scope* sc : scopeStack) {
    if (sc->type == ScopeType::Block &&
        static_cast<BlockScope*>(sc)->isDeferPayload) {
      error(s->line, "\"return\" cannot be used in a defer statement. ");
      return;
    }
  }
  // 顺序：先结算，再求返回值，最后 Return（结算 → PushValue → Return）。
  // 结算先于退出动作，与块退出一致——defer 可以影响返回值。
  for (int i = static_cast<int>(scopeStack.size()) - 1; i >= 0; --i) {
    ScopeType t = scopeStack[i]->type;
    if (t == ScopeType::Block || t == ScopeType::File) {
      spliceDefers(static_cast<BlockScope*>(scopeStack[i]));
    } else if (t == ScopeType::While) {
      // OQ-13：整环清理挂在 WhileScope 这一层，按作用域由内向外结算——
      // 体块 defer 之后、外层 defer 之前，正好是 __iter:delete 的位置。
      spliceExitCleanup(static_cast<WhileScope*>(scopeStack[i]));
    }
  }
  for (auto& e : s->exprs)
    Visit(e.get());
  emitOp(Opcode::Return);
  emitIndex(static_cast<int>(s->exprs.size()));
  prog->maxReturnNum =
      std::max(prog->maxReturnNum, static_cast<int>(s->exprs.size()));
  stmtTerminates = true;
  // Return 会让 VM 直接跳到 code 末尾，栈上的返回值不回收
}

void Compiler::onVisitExportStmt(AST::ExportStmt* s) {
  if (scopeStack.size() > 1)
    error(s->line, "\"export\" can only be used at top scope. ");
  FileScope* fs = fileScope();
  for (const auto& id : s->idents) {
    if (fs->idMap.find(id) != fs->idMap.end()) {
      error(s->line, "duplicate export of \"" + narrowAscii(id) + "\". ");
      continue;
    }
    declareExported(id, varAlloc.newUniqueVar(id));
  }
}

void Compiler::onVisitBlockStmt(AST::BlockStmt* s) {
  BlockScope* bs = pushScope<BlockScope>();
  Visit(&s->prog);
  // 块尾结算：本 scope 的 defer 在这里执行（LIFO）。块体以终止语句结尾时
  // 这里不可达（return 出口已结算、break/continue 出口就地结算过）——
  // 跳过，避免拼出不可达的副本。
  if (!stmtTerminates)
    spliceDefers(bs);
  bs->defers.clear();  // 最终结算：途中出口（break/return）已各拼过副本
  popScope();
  for (auto& kv : bs->idMap)  // 回收局部变量索引
    varAlloc.freeVar(kv.second);
}

// OQ-2：条件是否为「解析期折叠后的字面量常量」；是则按语言真值表给出
// 静态真值。truthy（expr_optim）是真值表的单一实现，这里只补常量判断。
static bool constCondTruth(const AST::Expr* e, bool& truth) {
  if (!ExpressionOptimizer::isConstExpr(e))
    return false;
  truth = ExpressionOptimizer::truthy(e);
  return true;
}

void Compiler::onVisitIfStmt(AST::IfStmt* s) {
  if (s->cond == nullptr)
    return;
  // OQ-2（2026-11-09 落地）：字面量条件折叠。条件是常量字面量时按真值表
  // 静态判定——常量真只发该分支（零条件、零跳转指令），常量假整支消除
  // （体不访问，其中的 defer 不登记，与死代码消除一致）；链上遇到非常量
  // 条件才走普通发射路径，其后不再折（非常量打头时保守：嵌套折叠的收益
  // 不抵多路回填的复杂度）。常量真的分支体是链的最后一段发射——体走完
  // 就到链尾，不需要出口 GoTo。
  std::vector<int> gotoEndIndices;
  int pendingFalse = -1;  // 上一个「条件为假」占位（-1 = 无）
  bool allBodiesTerminate = true;
  bool anyBodyEmitted = false;
  bool fallthroughResolved = false;  // 「一路为假」的落空路径被 else / 常量真接住
  bool chainEnded = false;           // 常量真之后整条链不可达

  auto visitBranch = [&](AST::Prog& prog) {
    visitBodyAsBlock(prog);
    bool t = stmtTerminates;
    allBodiesTerminate = allBodiesTerminate && t;
    anyBodyEmitted = true;
    return t;
  };
  auto closePendingFalse = [&]() {
    if (pendingFalse >= 0) {
      patchIndex(pendingFalse, codeSize());
      pendingFalse = -1;
    }
  };

  bool truth = false;
  if (constCondTruth(s->cond.get(), truth)) {
    if (truth) {  // 常量真：整条链只剩这一个分支体
      visitBranch(s->firstProg);
      fallthroughResolved = true;
      chainEnded = true;
    }
    // 常量假：跳过，看 elifs / else
  } else {  // 非常量：普通发射
    Visit(s->cond.get());
    emitOp(Opcode::If);
    stackSize.dec();
    pendingFalse = emitPlaceholder();
    if (!visitBranch(s->firstProg)) {
      emitOp(Opcode::GoTo);
      gotoEndIndices.push_back(emitPlaceholder());
    }
  }
  for (auto& elif : s->elifs) {
    if (chainEnded || elif.cond == nullptr)
      continue;
    if (constCondTruth(elif.cond.get(), truth)) {
      if (truth) {  // 常量真：之前的假路径在这里进体，链到此为止
        closePendingFalse();
        visitBranch(elif.prog);
        fallthroughResolved = true;
        chainEnded = true;  // 其后的 elif / else 不可达
      }
      // 常量假：跳过该分支（pendingFalse 留给下一个真分支 / else 回填）
      continue;
    }
    closePendingFalse();  // 假路径从上一个占位跳到本分支条件处
    Visit(elif.cond.get());
    emitOp(Opcode::If);
    stackSize.dec();
    pendingFalse = emitPlaceholder();
    if (!visitBranch(elif.prog)) {
      emitOp(Opcode::GoTo);
      gotoEndIndices.push_back(emitPlaceholder());
    }
  }
  if (!chainEnded && s->elseProg) {
    closePendingFalse();
    visitBranch(*s->elseProg);
    fallthroughResolved = true;
  }
  if (pendingFalse >= 0)  // 链以非常量条件结尾且无 else：假路径跳到链尾
    patchIndex(pendingFalse, codeSize());
  for (int pos : gotoEndIndices)
    patchIndex(pos, codeSize());
  // if 语句的终止性：所有可达分支体终止，且「一路为假」的落空路径被
  // else / 常量真接住——否则那条路径直接落到 if 之后，不算终止。
  stmtTerminates = anyBodyEmitted && allBodiesTerminate && fallthroughResolved;
}

void Compiler::onVisitWhileStmt(AST::WhileStmt* s) {
  // OQ-2：常量条件折叠——常量真折叠为无条件循环（其后语句按真死循环
  // 消除），常量假整环消除（体不访问，其中的 defer 不登记）。
  bool truth = false;
  bool condConst = s->cond != nullptr && constCondTruth(s->cond.get(), truth);
  bool eliminate = condConst && !truth;

  WhileScope* ws = pushScope<WhileScope>();
  ws->startIndex = codeSize();  // continue 回到这里
  int caseGotoEndPos = -1;
  if (s->cond != nullptr && !condConst) {  // 非常量条件才发射判断
    Visit(s->cond.get());
    emitOp(Opcode::If);
    stackSize.dec();
    caseGotoEndPos = emitPlaceholder();
  }
  if (eliminate) {  // 常量假：体永不执行，整环消除（break/continue 无可达）
    stmtTerminates = false;
    popScope();
    return;
  }
  // sawBreak 按 while 配对保存/恢复：嵌套循环里的 break 只算最内层的
  bool savedSawBreak = sawBreak;
  sawBreak = false;
  visitBodyAsBlock(s->prog);
  bool bodyTerm = stmtTerminates;
  bool bodySawBreak = sawBreak;
  sawBreak = savedSawBreak;
  if (!bodyTerm) {  // 体终止（return/break/continue 收尾）则回跳是死代码
    emitOp(Opcode::GoTo);
    emitIndex(ws->startIndex);
  }
  for (int pos : ws->breakIndices)
    patchIndex(pos, codeSize());
  for (int pos : ws->continueIndices)
    patchIndex(pos, ws->startIndex);  // 普通 while 仍是循环头；产物不变
  // [偏离参考实现 4] 条件可省。参考实现这里无条件回填 case_goto_end_idx，
  // 无条件 while 时它会写成 code[0] = len(code)，把第一条指令改成跳转目标。
  if (caseGotoEndPos >= 0)
    patchIndex(caseGotoEndPos, codeSize());
  // while 的终止性：无条件（含折叠为真的常量条件，OQ-2）且体不含本层
  // break 的真死循环才永不退出。
  stmtTerminates =
      (s->cond == nullptr || (condConst && truth)) && !bodySawBreak;
  popScope();
}

// ==================== OQ-13：for 语句降级 ====================
void Compiler::onVisitForStmt(AST::ForStmt* s) {
  if (s == nullptr)
    return;
  WhileScope* ws = pushScope<WhileScope>();
  BlockScope* wrapper = pushScope<BlockScope>();  // init / 迭代器槽的外层块
  int iterIdx = -1;
  int slotCreate = -1, slotAtEnd = -1, slotValue = -1, slotNext = -1,
      slotDelete = -1;

  if (s->kind == AST::ForKind::In) {
    const std::u16string& p = iterator.prefix;
    slotCreate = ensureImplicitExport(p + u"create");
    slotAtEnd = ensureImplicitExport(p + u"at_end");
    slotValue = ensureImplicitExport(p + u"value");
    slotNext = ensureImplicitExport(p + u"next");
    slotDelete = ensureImplicitExport(p + u"delete");
    // 迭代器用内部槽：不进 idMap，用户源码引用不到。
    iterIdx = varAlloc.newVar();
    // Assign 要的是 [ref, value]：先压迭代器槽的 ref，再让 create 的结果落在栈顶。
    emitOp(Opcode::PushId);
    emitIndex(iterIdx);
    stackSize.inc();
    emitHostCall(slotCreate, {});
    emitOp(Opcode::Assign);
    stackSize.dec(2);

    // 整环清理片段先录到临时 Program，再在 loopEnd / return 两处拼接。
    Program* saved = prog;
    Program cleanup;
    prog = &cleanup;
    emitHostCall(slotDelete, {iterIdx});
    emitOp(Opcode::Pop);
    stackSize.dec();
    prog = saved;
    ws->exitCleanup = cleanup.opcodes;
  } else if (s->init != nullptr) {
    Visit(s->init.get());
  }

  ws->startIndex = codeSize();
  int condPos = -1;
  if (s->kind == AST::ForKind::In) {
    emitHostCall(slotAtEnd, {iterIdx});
    // at_end 为真 = 耗尽；If 是「假才跳」，故先取反再跳 loopEnd。
    emitOp(Opcode::Not);
    emitOp(Opcode::If);
    stackSize.dec();
    condPos = emitPlaceholder();
  } else if (s->cond != nullptr) {
    Visit(s->cond.get());
    emitOp(Opcode::If);
    stackSize.dec();
    condPos = emitPlaceholder();
  }

  bool savedSawBreak = sawBreak;
  sawBreak = false;
  if (s->kind == AST::ForKind::In) {
    // 循环变量绑在体块内：编译期一个槽，运行期每轮 Assign 覆盖。
    BlockScope* bs = pushScope<BlockScope>();
    int varIdx = varAlloc.newVar();
    if (bs->idMap.find(s->ident) != bs->idMap.end()) {
      error(s->line,
            "duplicate declaration of '" + narrowAscii(s->ident) + "'. ");
      varAlloc.freeVar(varIdx);
      varIdx = -1;
    } else {
      declareLocal(bs, s->ident, varIdx);
      emitOp(Opcode::PushId);
      emitIndex(varIdx);
      stackSize.inc();
      emitHostCall(slotValue, {iterIdx});
      emitOp(Opcode::Assign);
      stackSize.dec(2);
    }
    Visit(&s->prog);
    if (!stmtTerminates)
      spliceDefers(bs);
    bs->defers.clear();
    popScope();
    for (auto& kv : bs->idMap)
      varAlloc.freeVar(kv.second);
  } else {
    visitBodyAsBlock(s->prog);
  }
  bool bodyTerm = stmtTerminates;
  bool bodySawBreak = sawBreak;
  sawBreak = savedSawBreak;

  // step / next 必须发射两种路径：正常落到循环尾，或 continue 跳进来。
  // 体终止但存在 continue 时也要发，否则 continue 会跳到空片段里。
  bool emitStep = !bodyTerm || !ws->continueIndices.empty();
  int stepStart = codeSize();
  if (emitStep) {
    if (s->kind == AST::ForKind::In) {
      emitHostCall(slotNext, {iterIdx});
      emitOp(Opcode::Pop);
      stackSize.dec();
    } else if (s->step != nullptr) {
      Visit(s->step.get());
    }
    emitOp(Opcode::GoTo);
    emitIndex(ws->startIndex);
  }
  for (int pos : ws->continueIndices)
    patchIndex(pos, emitStep ? stepStart : ws->startIndex);

  int loopEnd = codeSize();
  for (short op : ws->exitCleanup)
    prog->opcodes.push_back(op);
  for (int pos : ws->breakIndices)
    patchIndex(pos, loopEnd);
  if (condPos >= 0)
    patchIndex(condPos, loopEnd);

  // for-in 的 at_end 是可退出的条件，所以永不算死循环；三段式与 while 同。
  stmtTerminates = (s->kind == AST::ForKind::Classic && s->cond == nullptr &&
                    !bodySawBreak);
  popScope();  // wrapper
  for (auto& kv : wrapper->idMap)
    varAlloc.freeVar(kv.second);
  if (iterIdx >= 0)
    varAlloc.freeVar(iterIdx);
  popScope();  // WhileScope
}

void Compiler::onVisitAssignStmt(AST::AssignStmt* s) {
  // 解析因「嵌套太深」中止时，子表达式可能为空（Parser 已把错误记进 errors，
  // 调用方见错就不该再 Compile）。这里只兜住崩溃，不做语义修正。
  if (s == nullptr || s->leftExpr == nullptr)
    return;
  if (s->leftExpr->type == AST::NodeType::IdentExpr) {
    AST::IdentExpr& e = *static_cast<AST::IdentExpr*>(s->leftExpr.get());
    BlockScope* host = deferOrderFloor >= 0 ? resolveAtSplice(e.ident)
                                            : findIdentHost(e.ident);
    int idx = 0;
    if (host != nullptr) {
      idx = host->idMap[e.ident];
    } else {  // 未声明，当作 export 变量，登记到文件作用域。
      declareExported(e.ident, varAlloc.newUniqueVar(e.ident),
                      /*implicitExport=*/true);
      idx = fileScope()->idMap[e.ident];
    }
    emitOp(Opcode::PushId);  // 压的是变量本身，不是值，否则无法赋值
    emitIndex(idx);
    stackSize.inc();
  } else {  // 可能是使用者设计的数组元素引用、对象成员引用等。压入值。
    Visit(s->leftExpr.get());
  }
  Visit(s->rightExpr.get());
  emitOp(Opcode::Assign);
  stackSize.dec(2);
}

void Compiler::onVisitCompoundAssignStmt(AST::CompoundAssignStmt* s) {
  // OQ-14：左值只求值一次。降级为 ref + Load + rhs + Op + Assign：
  //   Load 非破坏地读引用（[ref] → [ref, value]），ref 留在栈底供 Assign 写回。
  // 与 onVisitAssignStmt 前半段同样的 ref 逻辑：裸标识符走 PushId，
  // 其余（对象成员 / 宿主索引）走 Visit 压出 Handle。
  if (s == nullptr || s->leftExpr == nullptr)
    return;
  if (s->leftExpr->type == AST::NodeType::IdentExpr) {
    AST::IdentExpr& e = *static_cast<AST::IdentExpr*>(s->leftExpr.get());
    BlockScope* host = deferOrderFloor >= 0 ? resolveAtSplice(e.ident)
                                            : findIdentHost(e.ident);
    int idx = 0;
    if (host != nullptr) {
      idx = host->idMap[e.ident];
    } else {
      declareExported(e.ident, varAlloc.newUniqueVar(e.ident),
                      /*implicitExport=*/true);
      idx = fileScope()->idMap[e.ident];
    }
    emitOp(Opcode::PushId);
    emitIndex(idx);
    stackSize.inc();
  } else {
    Visit(s->leftExpr.get());  // 宿主引用型左值：压出 Handle
  }
  emitOp(Opcode::Load);  // [ref] → [ref, old]
  stackSize.inc();
  Visit(s->rightExpr.get());                  // [ref, old, rhs]
  emitOp(compoundAssignOpcode(s->op));        // [ref, old op rhs]，弹 2 压 1
  stackSize.dec();                            // 二元运算净 -1
  emitOp(Opcode::Assign);                     // []，AtTop(2)=ref 写回，弹 2
  stackSize.dec(2);
}

void Compiler::onVisitBreakStmt(AST::BreakStmt* s) {
  // 找最内层 WhileScope。途中先撞到 defer 载荷边界 = 目标循环在载荷外：
  // 载荷在退出点才执行，break 从收尾代码里跳回主流程是灾难语义，禁。
  int wi = -1;
  for (int i = static_cast<int>(scopeStack.size()) - 1; i >= 0; --i) {
    Scope* sc = scopeStack[i];
    if (sc->type == ScopeType::While) {
      wi = i;
      break;
    }
    if (sc->type == ScopeType::Block &&
        static_cast<BlockScope*>(sc)->isDeferPayload) {
      error(s->line, "\"break\" cannot cross a defer statement. ");
      return;
    }
  }
  if (wi < 0) {
    error(s->line, "cannot use \"break\" outside of a loop. ");
    return;
  }
  // 结算 break 越过的所有块：从最内层到循环体块（不含 WhileScope 本身、
  // 不含循环外的任何 scope）。运行时 break 直接跳循环尾，这些块的正常
  // 块尾拼接不会执行到，必须在跳转前就地结算。
  for (int i = static_cast<int>(scopeStack.size()) - 1; i > wi; --i) {
    if (scopeStack[i]->type == ScopeType::Block)
      spliceDefers(static_cast<BlockScope*>(scopeStack[i]));
  }
  emitOp(Opcode::GoTo);
  static_cast<WhileScope*>(scopeStack[wi])->breakIndices.push_back(
      emitPlaceholder());
  sawBreak = true;  // 告知最内层 while：本层有 break（死循环判定用）
  stmtTerminates = true;
}

void Compiler::onVisitContinueStmt(AST::ContinueStmt* s) {
  // 同 break：continue 也退出循环体块，体块的 defer 必须先结算。
  int wi = -1;
  for (int i = static_cast<int>(scopeStack.size()) - 1; i >= 0; --i) {
    Scope* sc = scopeStack[i];
    if (sc->type == ScopeType::While) {
      wi = i;
      break;
    }
    if (sc->type == ScopeType::Block &&
        static_cast<BlockScope*>(sc)->isDeferPayload) {
      error(s->line, "\"continue\" cannot cross a defer statement. ");
      return;
    }
  }
  if (wi < 0) {
    error(s->line, "cannot use \"continue\" outside of a loop. ");
    return;
  }
  for (int i = static_cast<int>(scopeStack.size()) - 1; i > wi; --i) {
    if (scopeStack[i]->type == ScopeType::Block)
      spliceDefers(static_cast<BlockScope*>(scopeStack[i]));
  }
  emitOp(Opcode::GoTo);
  // OQ-13：目标由循环末尾回填（while → 循环头，for → step / next）。
  static_cast<WhileScope*>(scopeStack[wi])->continueIndices.push_back(
      emitPlaceholder());
  stmtTerminates = true;
}

void Compiler::onVisitDeferStmt(AST::DeferStmt* s) {
  BlockScope* bs = topBlockScope();
  if (bs == nullptr)
    return;  // 不可能：FileScope 常驻栈底
  // 纯编译期登记，defer 语句位置零指令。载荷在退出点才编译（每个退出点
  // 各编译一次——If/GoTo 操作数是绝对下标，编译一次再拷贝会破坏跳转目标）。
  bs->defers.push_back({s->stmt.get(), s->line, declCounter});
}

void Compiler::onVisitNullExpr() {
  emitOp(Opcode::PushNull);
  stackSize.inc();
}

void Compiler::onVisitBoolExpr(AST::BoolExpr* e) {
  emitOp(e->value ? Opcode::PushTrue : Opcode::PushFalse);
  stackSize.inc();
}

void Compiler::onVisitIntExpr(AST::IntExpr* e) {
  emitOp(Opcode::PushInt);
  emitIndex(constIndex(prog->intConsts, e->value));
  stackSize.inc();
}

void Compiler::onVisitFloatExpr(AST::FloatExpr* e) {
  emitOp(Opcode::PushFloat);
  emitIndex(constIndex(prog->floatConsts, e->value));
  stackSize.inc();
}

void Compiler::onVisitStringExpr(AST::StringExpr* e) {
  emitOp(Opcode::PushString);
  emitIndex(constIndex(prog->stringConsts, e->value));
  stackSize.inc();
}

void Compiler::onVisitBinArrExpr(AST::BinArrExpr* e) {
  emitOp(Opcode::PushBinArr);
  emitIndex(constIndex(prog->binArrConsts, e->value));
  stackSize.inc();
}

void Compiler::onVisitIdentExpr(AST::IdentExpr* e) {
  BlockScope* host = deferOrderFloor >= 0 ? resolveAtSplice(e->ident)
                                          : findIdentHost(e->ident);
  int idx = 0;
  if (host != nullptr) {
    idx = host->idMap[e->ident];
  } else {  // 未声明，当作 export 变量，登记到文件作用域。
    declareExported(e->ident, varAlloc.newUniqueVar(e->ident),
                    /*implicitExport=*/true);
    idx = fileScope()->idMap[e->ident];
  }
  emitOp(Opcode::PushValue);
  emitIndex(idx);
  stackSize.inc();
}

void Compiler::onVisitArgcExpr() {
  emitOp(Opcode::ArgNum);
  stackSize.inc();
}

void Compiler::onVisitArgsExpr(AST::ArgsExpr* e) {
  Visit(e->keyExpr.get());
  emitOp(Opcode::GetArg);  // 弹下标、压结果，栈大小不变
}

void Compiler::onVisitUnaryOpExpr(AST::UnaryOpExpr* e) {
  Visit(e->expr.get());
  if (e->op == TokenType::Not)
    emitOp(Opcode::Not);
  else if (e->op == TokenType::Sub)
    emitOp(Opcode::Minus);
  // 一元指令：弹 1 压 1，栈大小不变
}

void Compiler::onVisitBinaryOpExpr(AST::BinaryOpExpr* e) {
  if (e->op == TokenType::Or) {
    onVisitOrExpr(e);
    return;
  }
  if (e->op == TokenType::And) {
    onVisitAndExpr(e);
    return;
  }
  Visit(e->leftExpr.get());
  Visit(e->rightExpr.get());
  emitOp(binaryOpcode(e->op));
  stackSize.dec();  // 弹 2 压 1
}

void Compiler::onVisitOrExpr(AST::BinaryOpExpr* e) {
  Visit(e->leftExpr.get());
  emitOp(Opcode::If);
  stackSize.dec();
  int firstIfPos = emitPlaceholder();
  int depthAtIfTarget = stackSize.size;  // If 已弹掉条件，这就是汇合点深度
  emitOp(Opcode::PushTrue);
  stackSize.inc();
  emitOp(Opcode::GoTo);
  int gotoEnd1 = emitPlaceholder();
  patchIndex(firstIfPos, codeSize());
  stackSize.converge(depthAtIfTarget);  // 后面接的是「左侧为假」这条路径

  Visit(e->rightExpr.get());
  emitOp(Opcode::If);
  stackSize.dec();
  int secondIfPos = emitPlaceholder();
  depthAtIfTarget = stackSize.size;
  emitOp(Opcode::PushTrue);
  stackSize.inc();
  emitOp(Opcode::GoTo);
  int gotoEnd2 = emitPlaceholder();
  patchIndex(secondIfPos, codeSize());
  stackSize.converge(depthAtIfTarget);

  emitOp(Opcode::PushFalse);  // 两侧都不成立
  stackSize.inc();
  patchIndex(gotoEnd1, codeSize());
  patchIndex(gotoEnd2, codeSize());
}

void Compiler::onVisitAndExpr(AST::BinaryOpExpr* e) {
  Visit(e->leftExpr.get());
  emitOp(Opcode::If);
  stackSize.dec();
  int firstIfPos = emitPlaceholder();
  Visit(e->rightExpr.get());
  emitOp(Opcode::If);
  stackSize.dec();
  int secondIfPos = emitPlaceholder();
  int depthAtIfTarget = stackSize.size;  // 两侧都为真才落下 false 的那条路径
  emitOp(Opcode::PushTrue);
  stackSize.inc();
  emitOp(Opcode::GoTo);
  int gotoEnd = emitPlaceholder();
  patchIndex(firstIfPos, codeSize());
  patchIndex(secondIfPos, codeSize());
  stackSize.converge(depthAtIfTarget);
  emitOp(Opcode::PushFalse);
  stackSize.inc();
  patchIndex(gotoEnd, codeSize());
}

void Compiler::onVisitCallExpr(AST::CallExpr* e) {
  Visit(e->callee.get());
  for (auto& a : e->args)
    Visit(a.get());
  emitOp(Opcode::Call);
  emitIndex(static_cast<int>(e->args.size()));
  stackSize.dec(
      static_cast<int>(e->args.size()));  // callee+args 换成 1 个返回值
}

void Compiler::onVisitAtExpr(AST::AtExpr* e) {
  Visit(e->container.get());
  for (auto& k : e->keyExprs)
    Visit(k.get());
  emitOp(Opcode::At);
  emitIndex(static_cast<int>(e->keyExprs.size()));
  stackSize.dec(static_cast<int>(e->keyExprs.size()));
}

void Compiler::onVisitMemberExpr(AST::MemberExpr* e) {
  // 两种降级都委托给已有的 At 编译路径，只决定「谁在 container 位、谁在 key 位」：
  //   Subscript：At(a, "m")        ←→ 手写 a["m"]
  //   Prefix   ：At(prefix+m, a)   ←→ 手写 __obj:at:m[a]
  // 用栈上的临时节点走 Visit()，不消费 e 的子节点（defer 载荷会重编译同一棵树）。
  if (memberAccess.mode == MemberAccessConfig::Mode::Subscript) {
    AST::StringExpr key;
    key.line = e->line;
    key.value = e->name;
    Visit(e->container.get());
    Visit(&key);
  } else {
    AST::IdentExpr container;
    container.line = e->line;
    container.ident = memberAccess.prefix + e->name;
    Visit(&container);
    Visit(e->container.get());
  }
  emitOp(Opcode::At);
  emitIndex(1);
  stackSize.dec();  // container + 1 key 换成 1 个结果
}

void Compiler::onVisitCustomOpcodeExpr(AST::CustomOpcodeExpr* e) {
  if (customOpcodeConfig == nullptr ||
      customOpcodeConfig->opcodes.find(e->opcodeName) ==
          customOpcodeConfig->opcodes.end()) {
    error(e->line,
          "undefined custom opcode \"" + narrowAscii(e->opcodeName) + "\". ");
    return;
  }
  const CustomOpcode& info = customOpcodeConfig->opcodes.at(e->opcodeName);
  if (!info.isVarArg && info.argNum != static_cast<short>(e->args.size())) {
    error(e->line, "custom opcode \"" + narrowAscii(e->opcodeName) +
                       "\" expected " + std::to_string(info.argNum) +
                       " args, but got " + std::to_string(e->args.size()) +
                       ". ");
  }
  for (auto& a : e->args)
    Visit(a.get());
  emitOp(static_cast<Opcode>(info.opcode));
  if (info.isVarArg)
    emitIndex(static_cast<int>(e->args.size()));
  // [偏离参考实现 3] 自定义指令没有 callee 入栈，结果仍占 1 格，
  //                  所以这里 dec(参数个数 - 1)，参考实现写的是
  //                  dec(参数个数)。
  stackSize.dec(static_cast<int>(e->args.size()) - 1);
}

// ==================== OQ-13：宿主函数与清理片段小工具 ====================
int Compiler::ensureImplicitExport(const std::u16string& name) {
  FileScope* fs = fileScope();
  auto it = fs->idMap.find(name);
  if (it != fs->idMap.end())
    return it->second;
  int idx = varAlloc.newUniqueVar(name);
  declareExported(name, idx, /*implicitExport=*/true);
  return idx;
}

void Compiler::emitPushedSlot(int idx) {
  emitOp(Opcode::PushValue);
  emitIndex(idx);
  stackSize.inc();
}

void Compiler::emitHostCall(int calleeSlot, const std::vector<int>& argSlots) {
  emitPushedSlot(calleeSlot);
  for (int arg : argSlots)
    emitPushedSlot(arg);
  emitOp(Opcode::Call);
  emitIndex(static_cast<int>(argSlots.size()));
  // callee + n 个实参换成 1 个返回值，净弹 n 个。
  stackSize.dec(static_cast<int>(argSlots.size()));
}

void Compiler::spliceExitCleanup(WhileScope* ws) {
  // 片段的栈效应已计入生成时的 maxSize（净 0），这里只追加字节。
  for (short op : ws->exitCleanup)
    prog->opcodes.push_back(op);
}

void Compiler::declareExported(const std::u16string& name, int idx,
                               bool implicitExport) {
  fileScope()->idMap[name] = idx;
  // 隐式导出（从未声明的宿主变量）记 -1：豁免 defer 冻结绑定检查。
  fileScope()->idOrder[name] = implicitExport ? -1 : declCounter++;
  prog->exports[name] = idx;
}

void Compiler::declareLocal(BlockScope* bs, const std::u16string& name,
                            int idx) {
  bs->idMap[name] = idx;
  bs->idOrder[name] = declCounter++;
}

void Compiler::visitBodyAsBlock(AST::Prog& prog) {
  BlockScope* bs = pushScope<BlockScope>();
  Visit(&prog);
  // 块尾结算（if 分支 / 循环体同普通块）。体以终止语句结尾时这里不可达，
  // 跳过——出口结算（return / break / continue）已就地拼过副本。
  if (!stmtTerminates)
    spliceDefers(bs);
  bs->defers.clear();  // 最终结算
  popScope();
  for (auto& kv : bs->idMap)
    varAlloc.freeVar(kv.second);
}

Opcode Compiler::binaryOpcode(TokenType op) {
  if (op == TokenType::EQ)
    return Opcode::EQ;
  if (op == TokenType::NE)
    return Opcode::NE;
  if (op == TokenType::LT)
    return Opcode::LT;
  if (op == TokenType::LE)
    return Opcode::LE;
  if (op == TokenType::GT)
    return Opcode::GT;
  if (op == TokenType::GE)
    return Opcode::GE;
  if (op == TokenType::Add)
    return Opcode::Add;
  if (op == TokenType::Sub)
    return Opcode::Sub;
  if (op == TokenType::Mul)
    return Opcode::Mul;
  if (op == TokenType::Div)
    return Opcode::Div;
  if (op == TokenType::IDiv)
    return Opcode::IDiv;
  if (op == TokenType::Mod)
    return Opcode::Mod;
  if (op == TokenType::Pow)
    return Opcode::Pow;
  return Opcode::Pop;  // 到不了：parser 只会用上面这些 op 构造 BinaryOpExpr
}

Opcode Compiler::compoundAssignOpcode(TokenType op) {
  switch (op) {
    case TokenType::AddAssign: return Opcode::Add;
    case TokenType::SubAssign: return Opcode::Sub;
    case TokenType::MulAssign: return Opcode::Mul;
    case TokenType::DivAssign: return Opcode::Div;
    case TokenType::ModAssign: return Opcode::Mod;
    case TokenType::IDivAssign: return Opcode::IDiv;
    case TokenType::PowAssign: return Opcode::Pow;
    default: return Opcode::Pop;  // 到不了：parser 只产出上述七个
  }
}

}  // namespace Stope
