#pragma once
#include <string>
#include <string_view>

namespace Stope {
enum class TokenType {
  Invalid,  // 无效
  Eof,      // 输入结尾
  Ident,    // 标识符
  Integer,  // 整数
  Float,    // 浮点数
  String,   // "..."
  BinArr,   // '...'
  Comma,    // ,
  Semi,     // ;
  LParen,   // (

  RParen,  // )
  LBrack,  // [
  RBrack,  // ]
  LBrace,  // {
  RBrace,  // }
  Assign,  // =
  Add,     // +
  Sub,     // -
  Mul,     // *
  Div,     // /

  IDiv,  // idiv
  Mod,   // %
  Pow,   // ^
  EQ,    // ==
  NE,    // !=
  LT,    // <
  LE,    // <=
  GT,    // >
  GE,    // >=
  Not,   // ! not

  And,       // && and
  Or,        // || or
  If,        // if
  Elif,      // elif
  Else,      // else
  Let,       // let
  Return,    // return
  While,     // while
  Break,     // break
  Continue,  // continue
  Defer,     // defer

  Null,    // null
  False,   // false
  True,    // true
  Args,    // args
  Argc,    // argc
  Export,  // export
  Custom,  // 自定义指令
  Dot,     // . 取成员（a.m）

  // 复合赋值（OQ-14）。追加在末尾，不插在运算符中间重排存量编号——
  // token 编号不进 golden（golden 用名字），插队只会平移后面所有编号。
  AddAssign,  // +=
  SubAssign,  // -=
  MulAssign,  // *=
  DivAssign,  // /=
  ModAssign,  // %=
  IDivAssign, // /i=
  PowAssign,  // ^=

  // for 循环（OQ-13）。追加在末尾，不重排存量编号。
  For,  // for
  In,   // in
};  // 共 58 个

union NumberValue {
  long long integer;
  double floating;
};

struct Token {
  TokenType type;
  int line;
  std::u16string_view lexeme;
  std::u16string parsed;
  NumberValue numberValue;
};

}  // namespace Stope
