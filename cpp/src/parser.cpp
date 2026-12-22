#include <stope/parser.hpp>

#include <array>
#include <cstdio>
#include <map>

namespace Stope {

// 七个复合赋值 token → 是否命中（OQ-14）。放在这里供 parseExprOrAssignStmt 判定；
// 运算符到 opcode 的映射在 Compiler::binaryOpcode，Parser 只记语法事实。
static bool isCompoundAssignToken(TokenType t) {
  switch (t) {
    case TokenType::AddAssign:
    case TokenType::SubAssign:
    case TokenType::MulAssign:
    case TokenType::DivAssign:
    case TokenType::ModAssign:
    case TokenType::IDivAssign:
    case TokenType::PowAssign:
      return true;
    default:
      return false;
  }
}

Parser::Parser(Lexer& lexer, CustomOpcodeConfig* customOpcodeConfig) {
  Reset(lexer, customOpcodeConfig);
}

void Parser::Reset(Lexer& lexer, CustomOpcodeConfig* customOpcodeConfig) {
  errors.clear();
  aborted = false;
  this->lexer = &lexer;  // 借用：Parser 不拥有词法器
  this->customOpcodeConfig = customOpcodeConfig;
  nextToken();
  nextToken();
}

void Parser::ParseProgram(AST::Prog& prog) {
  parseProg(prog, true, 1);
}

void Parser::parseProg(AST::Prog& prog, bool isTopLevel, int depth) {
  if (aborted)
    return;
  while (!aborted && curToken().type != TokenType::Eof) {
    if (curToken().type == TokenType::RBrace) {
      if (!isTopLevel) {  // 块内：正常结束，不跳过，交给外层处理。
        break;
      }
      // 顶层：孤立 "}" 没有配对，是错误
      error(curToken().line, "unexpected \"}\" at top level. ");
      nextToken();
      continue;
    }
    if (curToken().type == TokenType::Semi) {  // 空语句
      nextToken();
      continue;
    }
    AST::Stmt* stmt = parseStmtDispatch(depth);
    // 超限中止时子函数返回空：不追加、不再往下解析（否则拿着同一个 token
    // 反复调用会死循环）。
    if (stmt == nullptr)
      break;
    prog.stmts.emplace_back(std::unique_ptr<AST::Stmt>(stmt));
  }
}

// 语句分派：parseProg 循环体与 defer 载荷共用同一条链。"{" / ";" / "}"
// 等结构性 token 由调用方（parseProg 循环或 parseDeferStmt）处理。
AST::Stmt* Parser::parseStmtDispatch(int depth) {
  AST::Stmt* stmt = nullptr;
  if (curToken().type == TokenType::Let) {  // let
    stmt = parseLetStmt(depth);
  } else if (curToken().type == TokenType::Export) {  // export
    stmt = parseExportStmt(depth);
  } else if (curToken().type == TokenType::Return) {  // return
    stmt = parseReturnStmt(depth);
  } else if (curToken().type == TokenType::LBrace) {  // { ... }
    stmt = parseBlockStmt(depth);
  } else if (curToken().type == TokenType::If) {  // if
    stmt = parseIfStmt(depth);
  } else if (curToken().type == TokenType::While) {  // while
    stmt = parseWhileStmt(depth);
  } else if (curToken().type == TokenType::For) {  // for
    stmt = parseForStmt(depth);
  } else if (curToken().type == TokenType::Break) {  // break
    stmt = parseBreakStmt(depth);
  } else if (curToken().type == TokenType::Continue) {  // continue
    stmt = parseContinueStmt(depth);
  } else if (curToken().type == TokenType::Defer) {  // defer
    stmt = parseDeferStmt(depth);
  } else {  // 表达式语句或赋值语句
    stmt = parseExprOrAssignStmt(depth);
  }
  return stmt;
}

AST::DeferStmt* Parser::parseDeferStmt(int depth) {
  if (aborted)
    return nullptr;
  AST::DeferStmt* stmt = new AST::DeferStmt();
  stmt->line = curToken().line;
  nextToken();  // 跳过 defer
  if (curToken().type == TokenType::Semi ||
      curToken().type == TokenType::RBrace ||
      curToken().type == TokenType::Eof) {
    // 缺载荷。不推进（同 parseLetStmt 缺 ";" 的纪律）：";" 与 "}" 交给
    // 外层 parseProg 循环，否则死循环或吞掉外层的 "}"。
    error(curToken().line, "expected statement after \"defer\". ");
    return stmt;
  }
  // 载荷 +1：defer 可经「载荷 → 分派 → parseDeferStmt」递归（defer defer
  // defer …），深度上限必须能数到这种嵌套。
  stmt->stmt.reset(parseStmtDispatch(depth + 1));
  return stmt;
}

AST::LetStmt* Parser::parseLetStmt(int depth) {
  AST::LetStmt* stmt = new AST::LetStmt();
  stmt->line = curToken().line;
  stmt->hasAssign = false;
  nextToken();  // 跳过 let
  if (curToken().type != TokenType::Ident) {
    error(curToken().line, "expected identifier after \"let\". ");
    nextToken();
    return stmt;
  }
  stmt->idents.emplace_back(curToken().parsed);
  nextToken();
  if (curToken().type == TokenType::Semi) {  // 单个标识符且不赋值
    nextToken();
  } else if (curToken().type == TokenType::Comma) {  // 多个标识符，禁止赋值。
    for (;;) {
      if (curToken().type == TokenType::Comma &&
          peekToken().type == TokenType::Ident) {
        stmt->idents.emplace_back(peekToken().parsed);
        nextToken();
        nextToken();
      } else if (curToken().type == TokenType::Semi) {
        nextToken();
        break;
      } else if (curToken().type == TokenType::Eof ||
                 curToken().type == TokenType::RBrace) {
        // 缺 ";"。此处不能再推进：Eof 上 nextToken() 不前进会死循环，
        // 前进又会吞掉外层块的 "}" 导致解析错位。
        error(curToken().line, "expected \";\" in let statement. ");
        break;
      } else {
        error(curToken().line,
              "failed to parse let statement with multiple identifiers. ");
        nextToken();
      }
    }
  } else if (curToken().type == TokenType::Assign) {  // 有赋值
    stmt->hasAssign = true;
    nextToken();
    stmt->expr.reset(parseExpr(OpPrecedence::Lowest, depth));
    nextToken();
  } else {  // 其它
    error(curToken().line, "unexpected token in let statement. ");
    nextToken();
  }
  return stmt;
}

AST::ExportStmt* Parser::parseExportStmt(int /*depth*/) {
  AST::ExportStmt* stmt = new AST::ExportStmt();
  stmt->line = curToken().line;
  nextToken();  // 跳过 export
  if (curToken().type != TokenType::Ident) {
    error(curToken().line, "expected identifier after \"export\". ");
    nextToken();
    return stmt;
  }
  stmt->idents.emplace_back(curToken().parsed);
  nextToken();
  if (curToken().type == TokenType::Semi) {  // 单个标识符
    nextToken();
  } else if (curToken().type == TokenType::Comma) {
    for (;;) {
      if (curToken().type == TokenType::Comma &&
          peekToken().type == TokenType::Ident) {
        stmt->idents.emplace_back(peekToken().parsed);
        nextToken();
        nextToken();
      } else if (curToken().type == TokenType::Semi) {
        nextToken();
        break;
      } else if (curToken().type == TokenType::Eof ||
                 curToken().type == TokenType::RBrace) {
        // 缺 ";"。此处不能再推进：Eof 上 nextToken() 不前进会死循环，
        // 前进又会吞掉外层块的 "}" 导致解析错位。
        error(curToken().line, "expected \";\" in export statement. ");
        break;
      } else {
        error(curToken().line,
              "failed to parse export statement with multiple identifiers. ");
        nextToken();
      }
    }
  } else {  // 其它
    error(curToken().line, "unexpected token in export statement. ");
    nextToken();
  }
  return stmt;
}

AST::ReturnStmt* Parser::parseReturnStmt(int depth) {
  AST::ReturnStmt* stmt = new AST::ReturnStmt();
  stmt->line = curToken().line;
  nextToken();                               // 跳过 return
  if (curToken().type == TokenType::Semi) {  // 无返回值，exprs 为空
    nextToken();                             // 跳过 ;
    return stmt;
  }
  if (curToken().type == TokenType::Eof ||  // 缺 ";"，此时不能吞掉 } 或 Eof，
      curToken().type == TokenType::RBrace) {  // 否则外层块会解析错位
    error(curToken().line, "expected \";\" in return statement. ");
    return stmt;
  }
  stmt->exprs.emplace_back(  // 第一个表达式
      std::unique_ptr<AST::Expr>(parseExpr(OpPrecedence::Lowest, depth)));
  nextToken();  // 到达 , 或 ;
  for (;;) {    // ("," expr)*
    if (curToken().type == TokenType::Semi) {
      nextToken();
      break;
    } else if (curToken().type == TokenType::Comma) {
      nextToken();
      stmt->exprs.emplace_back(
          std::unique_ptr<AST::Expr>(parseExpr(OpPrecedence::Lowest, depth)));
      nextToken();
    } else {
      error(curToken().line, "expected \";\" or \",\" in return statement. ");
      nextToken();
      break;
    }
  }
  return stmt;
}

AST::BlockStmt* Parser::parseBlockStmt(int depth) {
  if (aborted)
    return nullptr;  // 已超限：不再构造/解析
  AST::BlockStmt* stmt = new AST::BlockStmt();
  stmt->line = curToken().line;
  nextToken();  // 跳过 {
  parseProg(stmt->prog, false, depth + 1);
  if (curToken().type != TokenType::RBrace) {
    error(curToken().line, "expected \"}\" at end of block statement. ");
  }
  nextToken();  // 跳过 }
  return stmt;
}

AST::IfStmt* Parser::parseIfStmt(int depth) {
  if (aborted)
    return nullptr;
  AST::IfStmt* stmt = new AST::IfStmt();
  stmt->line = curToken().line;
  nextToken();  // 跳过 if
  stmt->cond.reset(parseExpr(OpPrecedence::Lowest, depth));
  nextToken();  // 到达 {
  if (curToken().type != TokenType::LBrace) {
    error(curToken().line, "expected \"{\" in if statement. ");
    return stmt;
  }
  nextToken();  // 跳过 {
  parseProg(stmt->firstProg, false, depth + 1);
  if (curToken().type != TokenType::RBrace) {
    error(curToken().line, "expected \"}\" in if statement. ");
    return stmt;
  }
  nextToken();                                  // 跳过 }
  while (curToken().type == TokenType::Elif) {  // ("elif" expr "{" prog "}")*
    stmt->elifs.emplace_back(AST::IfStmtElif{});
    AST::IfStmtElif& elif = stmt->elifs.back();
    elif.line = curToken().line;
    nextToken();  // 跳过 elif
    elif.cond.reset(parseExpr(OpPrecedence::Lowest, depth));
    nextToken();
    if (curToken().type != TokenType::LBrace) {
      error(curToken().line, "expected \"{\" of elif. ");
      return stmt;
    }
    nextToken();  // 跳过 {
    parseProg(elif.prog, false, depth + 1);
    if (curToken().type != TokenType::RBrace) {
      error(curToken().line, "expected \"}\" of elif. ");
      return stmt;
    }
    nextToken();  // 跳过 }
  }
  if (curToken().type == TokenType::Else) {  // ("else" "{" prog "}")?
    stmt->elseProg.emplace();
    nextToken();
    if (curToken().type != TokenType::LBrace) {
      error(curToken().line, "expected \"{\" after else. ");
      return stmt;
    }
    nextToken();  // 跳过 {
    parseProg(stmt->elseProg.value(), false, depth + 1);
    if (curToken().type != TokenType::RBrace) {
      error(curToken().line, "expected \"}\" in if statement. ");
      return stmt;
    }
    nextToken();  // 跳过 }
  }
  return stmt;
}

AST::WhileStmt* Parser::parseWhileStmt(int depth) {
  if (aborted)
    return nullptr;
  AST::WhileStmt* stmt = new AST::WhileStmt();
  stmt->line = curToken().line;
  nextToken();                                 // 跳过 while
  if (curToken().type != TokenType::LBrace) {  // expr?
    stmt->cond.reset(parseExpr(OpPrecedence::Lowest, depth));
    nextToken();  // 到达 {
  }
  if (curToken().type != TokenType::LBrace) {
    error(curToken().line, "expected \"{\" in while statement. ");
    return stmt;
  }
  nextToken();  // 跳过 {
  parseProg(stmt->prog, false, depth + 1);
  if (curToken().type != TokenType::RBrace) {
    error(curToken().line, "expected \"}\" at end of while statement. ");
    return stmt;
  }
  nextToken();
  return stmt;
}

AST::Stmt* Parser::parseForStmt(int depth) {
  if (aborted)
    return nullptr;
  AST::ForStmt* stmt = new AST::ForStmt();
  stmt->line = curToken().line;
  nextToken();  // 跳过 for
  bool threePart = false;

  if (curToken().type == TokenType::Ident &&
      peekToken().type == TokenType::In) {  // for ident in expr { }
    stmt->kind = AST::ForKind::In;
    stmt->ident = curToken().parsed;
    nextToken();  // 到 in
    nextToken();  // 到 expr 起点
    stmt->expr.reset(parseExpr(OpPrecedence::Lowest, depth));
    nextToken();  // 到 {
  } else {
    stmt->kind = AST::ForKind::Classic;
    if (curToken().type == TokenType::LBrace) {  // for { }
      // 条件留空，等同 while { }
    } else if (curToken().type == TokenType::Let) {
      stmt->init.reset(parseLetStmt(depth));
      // parseLetStmt 的赋值分支停在 `;`（无赋值分支才吃掉），for 统一吞掉。
      if (curToken().type == TokenType::Semi)
        nextToken();
      threePart = true;
    } else if (curToken().type == TokenType::Semi) {  // for ; ...
      nextToken();  // 吃掉 init 的空位
      threePart = true;
    } else {
      AST::Expr* first = parseExpr(OpPrecedence::Lowest, depth);
      if (first == nullptr) {
        delete stmt;
        return nullptr;
      }
      nextToken();  // 到分隔符
      if (curToken().type == TokenType::Semi) {  // for init; ...
        AST::ExprStmt* init = new AST::ExprStmt();
        init->line = first->line;
        init->expr.reset(first);
        stmt->init.reset(init);
        nextToken();  // 吃掉 ;
        threePart = true;
      } else {  // for expr { } —— while 的语法别名
        stmt->cond.reset(first);
      }
    }
    if (threePart) {
      if (curToken().type != TokenType::Semi)
        stmt->cond.reset(parseExpr(OpPrecedence::Lowest, depth));
      nextToken();  // 到第二个 ; 或 {
      if (curToken().type == TokenType::Semi)
        nextToken();  // 吃掉第二个 ;，到 step
      if (curToken().type != TokenType::LBrace)
        stmt->step.reset(parseExprOrAssignStmt(depth, false));
    }
  }

  if (curToken().type != TokenType::LBrace) {
    error(curToken().line, "expected \"{\" in for statement. ");
    return stmt;
  }
  nextToken();  // 跳过 {
  parseProg(stmt->prog, false, depth + 1);
  if (curToken().type != TokenType::RBrace) {
    error(curToken().line, "expected \"}\" at end of for statement. ");
    return stmt;
  }
  nextToken();
  if (!threePart && stmt->kind == AST::ForKind::Classic) {
    // `for { }` / `for expr { }` 是 while 的语法别名：Parser 层直接折叠，
    // Compiler 与 golden 的 AST 形状都不引入新节点。
    AST::WhileStmt* whileStmt = new AST::WhileStmt();
    whileStmt->line = stmt->line;
    whileStmt->cond = std::move(stmt->cond);
    whileStmt->prog = std::move(stmt->prog);
    delete stmt;
    return whileStmt;
  }
  return stmt;
}

AST::BreakStmt* Parser::parseBreakStmt(int /*depth*/) {
  AST::BreakStmt* stmt = new AST::BreakStmt();
  stmt->line = curToken().line;
  nextToken();  // 跳过 break
  if (curToken().type != TokenType::Semi) {
    error(curToken().line, "expected \";\" in break statement. ");
  } else {
    nextToken();
  }
  return stmt;
}

AST::ContinueStmt* Parser::parseContinueStmt(int /*depth*/) {
  AST::ContinueStmt* stmt = new AST::ContinueStmt();
  stmt->line = curToken().line;
  nextToken();  // 跳过 continue
  if (curToken().type != TokenType::Semi) {
    error(curToken().line, "expected \";\" in continue statement. ");
  } else {
    nextToken();
  }
  return stmt;
}

AST::Stmt* Parser::parseExprOrAssignStmt(int depth) {
  return parseExprOrAssignStmt(depth, true);
}

// expectSemi=false 供 for 的 step 用：三段式 step 后面直接是 `{`，
// 没有分号；其余语句仍需吃掉分号（保持既有错误行为不变）。
AST::Stmt* Parser::parseExprOrAssignStmt(int depth, bool expectSemi) {
  AST::Stmt* stmt;
  AST::Expr* leftExpr = parseExpr(OpPrecedence::Lowest, depth);
  if (leftExpr == nullptr)
    return nullptr;  // 超限中止：下面要读 leftExpr->line
  nextToken();       // 到达 = / 复合赋值 / 分隔符
  if (curToken().type == TokenType::Semi) {
    if (expectSemi)
      nextToken();  // 跳过 ;
    AST::ExprStmt* s = new AST::ExprStmt();
    s->expr.reset(leftExpr);
    s->line = leftExpr->line;
    stmt = s;
  } else if (curToken().type == TokenType::Assign) {
    nextToken();  // 跳过 =
    AST::AssignStmt* s = new AST::AssignStmt();
    s->line = leftExpr->line;
    s->leftExpr.reset(leftExpr);
    s->rightExpr.reset(parseExpr(OpPrecedence::Lowest, depth));
    stmt = s;
    nextToken();  // 到达 ; 或 {
    if (expectSemi) {
      if (curToken().type != TokenType::Semi) {
        error(curToken().line, "expected \";\" at end of assign statement. ");
      }
      nextToken();
    }
  } else if (isCompoundAssignToken(curToken().type)) {
    TokenType op = curToken().type;
    nextToken();  // 跳过复合赋值运算符
    // 中性节点：leftExpr 只存一份，Compiler 会 Visit 两次（一次取 ref、
    // 一次经 Load 读值），不在这里复制子树——见 OQ-14 / compound-assign.md。
    AST::CompoundAssignStmt* s = new AST::CompoundAssignStmt();
    s->line = leftExpr->line;
    s->op = op;
    s->leftExpr.reset(leftExpr);
    s->rightExpr.reset(parseExpr(OpPrecedence::Lowest, depth));
    stmt = s;
    nextToken();  // 到达 ; 或 {
    if (expectSemi) {
      if (curToken().type != TokenType::Semi) {
        error(curToken().line,
              "expected \";\" at end of compound assign statement. ");
      }
      nextToken();
    }
  } else {
    if (!expectSemi && curToken().type == TokenType::LBrace) {
      // 三段式的 step 是裸表达式，后接 `{`，合法。
    } else {
      error(curToken().line,
            expectSemi ? "expected \";\" or \"=\". "
                       : "expected \"{\" at end of for step. ");
      // 不推进：当前 token 不是合法的语句边界，留给下一轮语句解析。
      // 否则会吞掉后续语句（PD-4d：f(1, 2 x; y; 里的 x; 被吞）。
    }
    AST::ExprStmt* s = new AST::ExprStmt();
    s->line = leftExpr->line;
    s->expr.reset(leftExpr);
    stmt = s;
  }
  return stmt;
}

OpPrecedence Parser::curPrecedence() {
  if (binopPrecMap().find(curToken().type) != binopPrecMap().end()) {
    return binopPrecMap().at(curToken().type);
  }
  return OpPrecedence::Lowest;
}

OpPrecedence Parser::peekPrecedence() {
  if (binopPrecMap().find(peekToken().type) != binopPrecMap().end()) {
    return binopPrecMap().at(peekToken().type);
  }
  return OpPrecedence::Lowest;
}

void Parser::optimizeInPlace(AST::Expr*& e) {
  if (constFolding)
    exprOptimizer.OptimizeInPlace(e);
}

AST::Expr* Parser::parseExpr(OpPrecedence prec, int depth) {
  // 深度检查只在这里和 parseProg 做 —— 只有这两处会递归。
  if (aborted)
    return nullptr;
  if (maxDepth > 0 && depth > maxDepth) {
    abortTooDeep(curToken().line);
    return nullptr;
  }
  if (prefixParseFns.find(curToken().type) == prefixParseFns.end()) {
    error(curToken().line, "no prefix parse function for token type. ");
    AST::Expr* e = new AST::Expr();
    e->line = curToken().line;
    return e;
  }
  AST::Expr* leftExpr = prefixParseFns.at(curToken().type)(*this, depth);
  if (leftExpr == nullptr)
    return nullptr;  // 子表达式已中止（括号会原样透出）
  while (!aborted && peekToken().type != TokenType::Semi &&
         prec < peekPrecedence()) {
    if (infixParseFns.find(peekToken().type) == infixParseFns.end()) {
      error(peekToken().line, "no infix parse function for token type. ");
      return leftExpr;
    }
    nextToken();
    leftExpr = infixParseFns.at(curToken().type)(*this, leftExpr, depth);
    if (leftExpr == nullptr)
      return nullptr;
  }
  return leftExpr;
}

void Parser::error(int line, const char* msg) {
  // 嵌套超限中止之后的一切错误（缺 "}"、expected ")" 之类）都是连锁反应，
  // 不再记账 —— 否则一个 12000 层的块嵌套能刷出上万条噪音。
  if (aborted)
    return;
  // if (line == lastErrorLine)
  //   return;
  // lastErrorLine = line;
  std::stringstream ss;
  ss << "line " << line << ": " << msg;
  errors.emplace_back(ss.str());
}

void Parser::abortTooDeep(int line) {
  char buf[64];
  std::snprintf(buf, sizeof buf, "nesting too deep (max %d). ", maxDepth);
  error(line, buf);  // 必须在置 aborted 之前，否则会被上面那句直接吞掉
  aborted = true;
}

Token& Parser::curToken() {
  return tokens[curTokenIdx];
}

Token& Parser::peekToken() {
  return tokens[(curTokenIdx + 1) % 2];
}

void Parser::nextToken() {
  curTokenIdx = (curTokenIdx + 1) % 2;
  lexer->NextToken(peekToken(), customOpcodeConfig);
}

AST::Expr* Parser::parseIdentExpr(Parser& p, int /*depth*/) {
  AST::IdentExpr* expr = new AST::IdentExpr();
  expr->line = p.curToken().line;
  expr->ident = p.curToken().parsed;
  return expr;
}

AST::Expr* Parser::parseNullExpr(Parser& p, int /*depth*/) {
  AST::NullExpr* expr = new AST::NullExpr();
  expr->line = p.curToken().line;
  return expr;
}

AST::Expr* Parser::parseBoolExpr(Parser& p, int /*depth*/) {
  AST::BoolExpr* expr = new AST::BoolExpr();
  expr->line = p.curToken().line;
  expr->value = p.curToken().type == TokenType::True;
  return expr;
}

AST::Expr* Parser::parseIntExpr(Parser& p, int /*depth*/) {
  AST::IntExpr* expr = new AST::IntExpr();
  expr->line = p.curToken().line;
  expr->value = p.curToken().numberValue.integer;
  return expr;
}

AST::Expr* Parser::parseFloatExpr(Parser& p, int /*depth*/) {
  AST::FloatExpr* expr = new AST::FloatExpr();
  expr->line = p.curToken().line;
  expr->value = p.curToken().numberValue.floating;
  return expr;
}

AST::Expr* Parser::parseStringExpr(Parser& p, int /*depth*/) {
  AST::StringExpr* expr = new AST::StringExpr();
  expr->line = p.curToken().line;
  expr->value = p.curToken().parsed;
  return expr;
}

AST::Expr* Parser::parseBinaryArray(Parser& p, int /*depth*/) {
  AST::BinArrExpr* expr = new AST::BinArrExpr();
  expr->line = p.curToken().line;
  Result res =
      p.binaryArrayParser.parseBinaryArray(p.curToken().lexeme, expr->value);
  if (res != Result::Success) {
    p.error(p.curToken().line, "invalid binary array. ");
  }
  return expr;
}

AST::Expr* Parser::parseArgcExpr(Parser& p, int /*depth*/) {
  AST::ArgcExpr* expr = new AST::ArgcExpr();
  expr->line = p.curToken().line;
  return expr;
}

AST::Expr* Parser::parseUnaryOpExpr(Parser& p, int depth) {
  AST::UnaryOpExpr* expr = new AST::UnaryOpExpr();
  expr->line = p.curToken().line;
  expr->op = p.curToken().type;
  p.nextToken();
  expr->expr.reset(p.parseExpr(OpPrecedence::Prefix, depth + 1));
  AST::Expr* out = expr;  // 自底向上：子表达式已折好，这里折自己
  p.optimizeInPlace(out);
  return out;
}

AST::Expr* Parser::parseParenExpr(Parser& p, int depth) {
  p.nextToken();
  AST::Expr* expr = p.parseExpr(OpPrecedence::Lowest, depth + 1);
  p.nextToken();
  if (p.curToken().type != TokenType::RParen) {
    p.error(p.curToken().line, "expected \")\". ");  // 不必 nextToken() ？
  }
  return expr;  // 停在 )
}

AST::Expr* Parser::parseCustomOpcodeExpr(Parser& p, int depth) {
  AST::CustomOpcodeExpr* expr = new AST::CustomOpcodeExpr();
  expr->line = p.curToken().line;
  expr->opcodeName = p.curToken().parsed;
  p.nextToken();  // 到达 (
  if (p.curToken().type != TokenType::LParen) {
    p.error(p.curToken().line, "expected \"(\" after custom opcode. ");
    p.nextToken();
    return expr;
  }
  p.nextToken();
  if (p.curToken().type == TokenType::RParen) {
  } else {  // expr ("," expr)*
    expr->args.emplace_back(p.parseExpr(OpPrecedence::Lowest, depth + 1));
    for (; p.peekToken().type == TokenType::Comma;) {  // ("," expr)*
      p.nextToken();
      p.nextToken();
      expr->args.emplace_back(p.parseExpr(OpPrecedence::Lowest, depth + 1));
    }
    if (p.peekToken().type != TokenType::RParen) {
      p.error(p.curToken().line, "expected \")\". ");
    }
    p.nextToken();  // 到达 )
  }
  return expr;
}

AST::Expr* Parser::parseArgsExpr(Parser& p, int depth) {
  AST::ArgsExpr* expr = new AST::ArgsExpr();
  expr->line = p.curToken().line;
  if (p.peekToken().type != TokenType::LBrack) {
    // 不推进（cur 停在 "args"）：把后续 token
    // 留给下一条语句，避免吞掉（PD-4c）。
    p.error(p.peekToken().line, "expected \"[\" after \"args\". ");
    return expr;
  }
  p.nextToken();  // 到达 [
  p.nextToken();
  expr->keyExpr.reset(p.parseExpr(OpPrecedence::Lowest, depth + 1));
  p.nextToken();
  if (p.curToken().type != TokenType::RBrack) {
    p.error(p.curToken().line, "expected \"]\". ");
  }
  return expr;
}

AST::Expr* Parser::parseBinaryOpExpr(Parser& p,
                                     AST::Expr* leftExpr,
                                     int depth) {
  if (leftExpr == nullptr)
    return nullptr;  // 左操作数已中止（正常路径进不来）
  AST::BinaryOpExpr* expr = new AST::BinaryOpExpr();
  expr->leftExpr.reset(leftExpr);
  expr->line = leftExpr->line;
  expr->op = p.curToken().type;
  OpPrecedence prec = p.curPrecedence();
  // 右结合，优先级 -1
  if (expr->op == TokenType::Pow) {
    prec = OpPrecedence(int(prec) - 1);
  }
  p.nextToken();
  expr->rightExpr.reset(p.parseExpr(prec, depth + 1));
  AST::Expr* out = expr;  // 两侧都已折好，折叠只在最深的节点先发生
  p.optimizeInPlace(out);
  return out;
}

AST::Expr* Parser::parseCallExpr(Parser& p, AST::Expr* calle, int depth) {
  if (calle == nullptr)
    return nullptr;
  AST::CallExpr* e = new AST::CallExpr();
  e->line = calle->line;
  e->callee.reset(calle);
  // 外层已保证此处是 (
  if (p.peekToken().type != TokenType::RParen) {  // expr ("," expr)*
    p.nextToken();                                // 到达第一个表达式
    e->args.emplace_back(p.parseExpr(OpPrecedence::Lowest, depth + 1));
    while (p.peekToken().type == TokenType::Comma) {  // ("," expr)*
      p.nextToken();                                  // 到达 ","
      p.nextToken();                                  // 到达下一个表达式
      e->args.emplace_back(p.parseExpr(OpPrecedence::Lowest, depth + 1));
    }
  }
  if (p.peekToken().type == TokenType::RParen) {
    p.nextToken();  // 跳过 )
  } else {          // 缺 ")" 时不推进，避免吞掉后面的 token
    p.error(p.peekToken().line, "expected \")\". ");
  }
  return e;
}

AST::Expr* Parser::parseAtExpr(Parser& p, AST::Expr* container, int depth) {
  if (container == nullptr)
    return nullptr;
  AST::AtExpr* e = new AST::AtExpr();
  e->line = container->line;
  e->container.reset(container);
  if (p.peekToken().type != TokenType::RBrack) {  // expr ("," expr)*
    p.nextToken();                                // 到达第一个表达式
    e->keyExprs.emplace_back(p.parseExpr(OpPrecedence::Lowest, depth + 1));
    while (p.peekToken().type == TokenType::Comma) {  // ("," expr)*
      p.nextToken();                                  // 到达 ","
      p.nextToken();                                  // 到达下一个表达式
      e->keyExprs.emplace_back(p.parseExpr(OpPrecedence::Lowest, depth + 1));
    }
  }
  if (p.peekToken().type == TokenType::RBrack) {
    p.nextToken();  // 跳过 ]
  } else {          // 缺 "]" 时不推进，避免吞掉后面的 token
    p.error(p.peekToken().line, "expected \"]\". ");
  }
  return e;
}

AST::Expr* Parser::parseMemberExpr(Parser& p, AST::Expr* container, int depth) {
  if (container == nullptr)
    return nullptr;
  AST::MemberExpr* e = new AST::MemberExpr();
  e->line = container->line;
  e->container.reset(container);
  // 进入此处时 curToken 是 "."，成员名在 peekToken。
  if (p.peekToken().type != TokenType::Ident) {
    p.error(p.peekToken().line, "expected identifier after \".\". ");
    return e;  // 不推进，把后续 token 留给外层
  }
  p.nextToken();  // 到达成员名
  e->name = p.curToken().parsed;
  (void)depth;  // 成员名是 token 载荷，不递归子表达式
  return e;
}

const std::map<TokenType, Parser::PrefixParseFn> Parser::prefixParseFns{
    {TokenType::Ident, parseIdentExpr},
    {TokenType::Null, parseNullExpr},
    {TokenType::False, parseBoolExpr},
    {TokenType::True, parseBoolExpr},
    {TokenType::Integer, parseIntExpr},
    {TokenType::Float, parseFloatExpr},
    {TokenType::String, parseStringExpr},
    {TokenType::BinArr, parseBinaryArray},
    {TokenType::Argc, parseArgcExpr},

    {TokenType::Sub, parseUnaryOpExpr},
    {TokenType::Not, parseUnaryOpExpr},
    {TokenType::LParen, parseParenExpr},
    {TokenType::Custom, parseCustomOpcodeExpr},
    {TokenType::Args, parseArgsExpr},
};

const std::map<TokenType, Parser::InfixParseFn> Parser::infixParseFns{
    {TokenType::Or, parseBinaryOpExpr},   {TokenType::And, parseBinaryOpExpr},
    {TokenType::EQ, parseBinaryOpExpr},   {TokenType::NE, parseBinaryOpExpr},
    {TokenType::LT, parseBinaryOpExpr},   {TokenType::LE, parseBinaryOpExpr},
    {TokenType::GT, parseBinaryOpExpr},   {TokenType::GE, parseBinaryOpExpr},
    {TokenType::Add, parseBinaryOpExpr},  {TokenType::Sub, parseBinaryOpExpr},
    {TokenType::Mul, parseBinaryOpExpr},  {TokenType::Div, parseBinaryOpExpr},
    {TokenType::IDiv, parseBinaryOpExpr}, {TokenType::Mod, parseBinaryOpExpr},
    {TokenType::Pow, parseBinaryOpExpr},

    {TokenType::LParen, parseCallExpr},   {TokenType::LBrack, parseAtExpr},
    {TokenType::Dot, parseMemberExpr},
};

}  // namespace Stope
