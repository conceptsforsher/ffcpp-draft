/* MPL 2.0 - js/frontend
 *
 * Лексер ES2023, рекурсивно-нисходящий парсер и компилятор байткода
 * (архитектурный аналог js/src/frontend/ из SpiderMonkey).
 */
#include "js/frontend.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <sstream>
#include <stdexcept>
#include <unordered_map>

namespace js {

//-----------------------------------------------------------------------------
// BytecodeChunk
//-----------------------------------------------------------------------------

int32_t BytecodeChunk::addConst(Value v) {
  if (v.isString()) {
    for (size_t i = 0; i < constants.size(); ++i) {
      if (constants[i].isString() && constants[i].strVal == v.strVal) {
        return static_cast<int32_t>(i);
      }
    }
  }
  constants.push_back(std::move(v));
  return static_cast<int32_t>(constants.size() - 1);
}

int32_t BytecodeChunk::addString(const std::string& s) {
  return addConst(Value::String(s));
}

int32_t BytecodeChunk::emit(OpCode op, int32_t operand, uint8_t flags,
                            uint32_t line) {
  code.push_back({op, operand, flags, line});
  return static_cast<int32_t>(code.size() - 1);
}

void BytecodeChunk::patchJump(int32_t instrIdx, int32_t targetIp) {
  if (instrIdx >= 0 && static_cast<size_t>(instrIdx) < code.size()) {
    code[static_cast<size_t>(instrIdx)].operand = targetIp;
  }
}

//-----------------------------------------------------------------------------
// Лексер ES2023 (TokenStream)
//-----------------------------------------------------------------------------

namespace {

enum class TokKind : uint8_t {
  Eof = 0,
  Ident,
  Number,
  BigInt,
  String,
  Template,  // сырое тело template literal между `...`
  RegExp,    // text = "pattern\0flags"

  // Ключевые слова
  KwVar,
  KwLet,
  KwConst,
  KwFunction,
  KwReturn,
  KwIf,
  KwElse,
  KwWhile,
  KwDo,
  KwFor,
  KwIn,
  KwOf,
  KwBreak,
  KwContinue,
  KwSwitch,
  KwCase,
  KwDefault,
  KwTry,
  KwCatch,
  KwFinally,
  KwThrow,
  KwNew,
  KwThis,
  KwClass,
  KwExtends,
  KwSuper,
  KwStatic,
  KwTypeof,
  KwVoid,
  KwDelete,
  KwInstanceof,
  KwTrue,
  KwFalse,
  KwNull,
  KwAsync,
  KwAwait,
  KwYield,

  // Пунктуация и операторы
  LParen,
  RParen,
  LBrace,
  RBrace,
  LBracket,
  RBracket,
  Semicolon,
  Comma,
  Dot,
  Spread,
  OptChain,
  Question,
  Colon,
  Arrow,

  Plus,
  Minus,
  Star,
  Slash,
  Percent,
  StarStar,
  PlusPlus,
  MinusMinus,

  Eq,
  EqEq,
  EqEqEq,
  Bang,
  BangEq,
  BangEqEq,
  Lt,
  LtEq,
  Gt,
  GtEq,

  Amp,
  AmpAmp,
  Pipe,
  PipePipe,
  Caret,
  Tilde,
  Nullish,
  Shl,
  Shr,
  UShr,

  PlusEq,
  MinusEq,
  StarEq,
  SlashEq,
  PercentEq,
  StarStarEq,
  AmpEq,
  PipeEq,
  CaretEq,
  ShlEq,
  ShrEq,
  UShrEq,
  AmpAmpEq,
  PipePipeEq,
  NullishEq,
};

struct Token {
  TokKind kind{TokKind::Eof};
  std::string text;
  double numVal{0.0};
  uint32_t line{1};
  bool precededByNewline{false};
};

struct ParseError : public std::runtime_error {
  uint32_t line;
  ParseError(const std::string& msg, uint32_t ln)
      : std::runtime_error(msg), line(ln) {}
};

void AppendUtf8CodePoint(uint32_t cp, std::string& out) {
  if (cp < 0x80U) {
    out.push_back(static_cast<char>(cp));
  } else if (cp < 0x800U) {
    out.push_back(static_cast<char>(0xC0U | (cp >> 6)));
    out.push_back(static_cast<char>(0x80U | (cp & 0x3FU)));
  } else if (cp < 0x10000U) {
    out.push_back(static_cast<char>(0xE0U | (cp >> 12)));
    out.push_back(static_cast<char>(0x80U | ((cp >> 6) & 0x3FU)));
    out.push_back(static_cast<char>(0x80U | (cp & 0x3FU)));
  } else {
    out.push_back(static_cast<char>(0xF0U | (cp >> 18)));
    out.push_back(static_cast<char>(0x80U | ((cp >> 12) & 0x3FU)));
    out.push_back(static_cast<char>(0x80U | ((cp >> 6) & 0x3FU)));
    out.push_back(static_cast<char>(0x80U | (cp & 0x3FU)));
  }
}

bool IsIdentStart(char c) {
  unsigned char u = static_cast<unsigned char>(c);
  return std::isalpha(u) || c == '_' || c == '$' || u >= 0x80;
}

bool IsIdentPart(char c) {
  unsigned char u = static_cast<unsigned char>(c);
  return std::isalnum(u) || c == '_' || c == '$' || u >= 0x80;
}

bool CanPrecedeRegex(TokKind prev) {
  switch (prev) {
    case TokKind::Ident:
    case TokKind::Number:
    case TokKind::BigInt:
    case TokKind::String:
    case TokKind::Template:
    case TokKind::RegExp:
    case TokKind::KwTrue:
    case TokKind::KwFalse:
    case TokKind::KwNull:
    case TokKind::KwThis:
    case TokKind::RParen:
    case TokKind::RBracket:
    case TokKind::RBrace:
    case TokKind::PlusPlus:
    case TokKind::MinusMinus:
      return false;
    default:
      return true;
  }
}

std::vector<Token> TokenizeJs(std::string_view src) {
  static const std::unordered_map<std::string_view, TokKind> kKeywords = {
      {"var", TokKind::KwVar},         {"let", TokKind::KwLet},
      {"const", TokKind::KwConst},     {"function", TokKind::KwFunction},
      {"return", TokKind::KwReturn},   {"if", TokKind::KwIf},
      {"else", TokKind::KwElse},       {"while", TokKind::KwWhile},
      {"do", TokKind::KwDo},           {"for", TokKind::KwFor},
      {"in", TokKind::KwIn},           {"of", TokKind::KwOf},
      {"break", TokKind::KwBreak},     {"continue", TokKind::KwContinue},
      {"switch", TokKind::KwSwitch},   {"case", TokKind::KwCase},
      {"default", TokKind::KwDefault}, {"try", TokKind::KwTry},
      {"catch", TokKind::KwCatch},     {"finally", TokKind::KwFinally},
      {"throw", TokKind::KwThrow},     {"new", TokKind::KwNew},
      {"this", TokKind::KwThis},       {"class", TokKind::KwClass},
      {"extends", TokKind::KwExtends}, {"super", TokKind::KwSuper},
      {"static", TokKind::KwStatic},   {"typeof", TokKind::KwTypeof},
      {"void", TokKind::KwVoid},       {"delete", TokKind::KwDelete},
      {"instanceof", TokKind::KwInstanceof},
      {"true", TokKind::KwTrue},       {"false", TokKind::KwFalse},
      {"null", TokKind::KwNull},       {"async", TokKind::KwAsync},
      {"await", TokKind::KwAwait},     {"yield", TokKind::KwYield},
  };

  std::vector<Token> out;
  size_t i = 0;
  const size_t n = src.size();
  uint32_t line = 1;
  bool sawNewline = false;

  auto parseEscape = [&]() -> std::string {
    if (i >= n) return "";
    char e = src[i++];
    switch (e) {
      case 'n': return "\n";
      case 'r': return "\r";
      case 't': return "\t";
      case 'b': return "\b";
      case 'f': return "\f";
      case 'v': return "\v";
      case '0': return std::string(1, '\0');
      case '\\': return "\\";
      case '\'': return "'";
      case '"': return "\"";
      case '`': return "`";
      case '$': return "$";
      case '\n': ++line; return "";
      case 'x': {
        if (i + 2 <= n) {
          std::string h(src.substr(i, 2));
          i += 2;
          uint32_t cp = static_cast<uint32_t>(std::strtoul(h.c_str(), nullptr, 16));
          std::string s;
          AppendUtf8CodePoint(cp, s);
          return s;
        }
        return "x";
      }
      case 'u': {
        if (i < n && src[i] == '{') {
          ++i;
          size_t s0 = i;
          while (i < n && src[i] != '}') ++i;
          std::string h(src.substr(s0, i - s0));
          if (i < n) ++i;
          uint32_t cp = static_cast<uint32_t>(std::strtoul(h.c_str(), nullptr, 16));
          std::string s;
          AppendUtf8CodePoint(cp, s);
          return s;
        }
        if (i + 4 <= n) {
          std::string h(src.substr(i, 4));
          i += 4;
          uint32_t cp = static_cast<uint32_t>(std::strtoul(h.c_str(), nullptr, 16));
          std::string s;
          AppendUtf8CodePoint(cp, s);
          return s;
        }
        return "u";
      }
      default:
        return std::string(1, e);
    }
  };

  while (i < n) {
    char c = src[i];
    if (c == '\n') {
      ++line;
      sawNewline = true;
      ++i;
      continue;
    }
    if (c == '\r' || c == ' ' || c == '\t' || c == '\f' || c == '\v') {
      ++i;
      continue;
    }
    // Однострочный комментарий //
    if (c == '/' && i + 1 < n && src[i + 1] == '/') {
      i += 2;
      while (i < n && src[i] != '\n') ++i;
      continue;
    }
    // Многострочный комментарий /* ... */
    if (c == '/' && i + 1 < n && src[i + 1] == '*') {
      i += 2;
      while (i + 1 < n && !(src[i] == '*' && src[i + 1] == '/')) {
        if (src[i] == '\n') {
          ++line;
          sawNewline = true;
        }
        ++i;
      }
      if (i + 1 < n) i += 2;
      continue;
    }

    Token tok;
    tok.line = line;
    tok.precededByNewline = sawNewline;
    sawNewline = false;

    // Строковый литерал
    if (c == '\'' || c == '"') {
      char q = c;
      ++i;
      std::string s;
      while (i < n && src[i] != q) {
        if (src[i] == '\\') {
          ++i;
          s.append(parseEscape());
        } else {
          if (src[i] == '\n') ++line;
          s.push_back(src[i++]);
        }
      }
      if (i >= n) throw ParseError("Unterminated string literal", tok.line);
      ++i;
      tok.kind = TokKind::String;
      tok.text = std::move(s);
      out.push_back(std::move(tok));
      continue;
    }

    // Шаблонный литерал `...` (поддерживает вложенные ${...})
    if (c == '`') {
      ++i;
      std::string raw;
      int braceDepth = 0;
      while (i < n) {
        if (braceDepth == 0 && src[i] == '`') {
          ++i;
          break;
        }
        if (src[i] == '\\' && i + 1 < n) {
          raw.push_back(src[i++]);
          if (src[i] == '\n') ++line;
          raw.push_back(src[i++]);
          continue;
        }
        if (src[i] == '$' && i + 1 < n && src[i + 1] == '{') {
          ++braceDepth;
          raw.append("${");
          i += 2;
          continue;
        }
        if (braceDepth > 0 && src[i] == '{') ++braceDepth;
        else if (braceDepth > 0 && src[i] == '}') --braceDepth;
        if (src[i] == '\n') ++line;
        raw.push_back(src[i++]);
      }
      tok.kind = TokKind::Template;
      tok.text = std::move(raw);
      out.push_back(std::move(tok));
      continue;
    }

    // RegExp литерал /pattern/flags
    if (c == '/' &&
        (out.empty() || CanPrecedeRegex(out.back().kind)) &&
        !(i + 1 < n && (src[i + 1] == '=' || src[i + 1] == '/' || src[i + 1] == '*'))) {
      ++i;
      std::string pattern;
      bool inClass = false;
      while (i < n) {
        if (src[i] == '\\' && i + 1 < n) {
          pattern.push_back(src[i++]);
          pattern.push_back(src[i++]);
          continue;
        }
        if (src[i] == '[') inClass = true;
        else if (src[i] == ']') inClass = false;
        else if (src[i] == '/' && !inClass) {
          ++i;
          break;
        }
        pattern.push_back(src[i++]);
      }
      std::string flags;
      while (i < n && std::isalpha(static_cast<unsigned char>(src[i]))) {
        flags.push_back(src[i++]);
      }
      tok.kind = TokKind::RegExp;
      tok.text = pattern + '\0' + flags;
      out.push_back(std::move(tok));
      continue;
    }

    // Числовой литерал
    if (std::isdigit(static_cast<unsigned char>(c)) ||
        (c == '.' && i + 1 < n && std::isdigit(static_cast<unsigned char>(src[i + 1])))) {
      size_t start = i;
      if (c == '0' && i + 1 < n &&
          (src[i + 1] == 'x' || src[i + 1] == 'X' ||
           src[i + 1] == 'b' || src[i + 1] == 'B' ||
           src[i + 1] == 'o' || src[i + 1] == 'O')) {
        char prefix = src[i + 1];
        int base = (prefix == 'x' || prefix == 'X') ? 16
                   : (prefix == 'b' || prefix == 'B') ? 2 : 8;
        i += 2;
        std::string digits;
        while (i < n && (std::isxdigit(static_cast<unsigned char>(src[i])) ||
                         src[i] == '_')) {
          if (src[i] != '_') digits.push_back(src[i]);
          ++i;
        }
        if (i < n && src[i] == 'n') {
          ++i;
          tok.kind = TokKind::BigInt;
          tok.text = std::string("0") + prefix + digits;
          out.push_back(std::move(tok));
          continue;
        }
        tok.kind = TokKind::Number;
        tok.numVal = static_cast<double>(std::strtoull(digits.c_str(), nullptr, base));
        out.push_back(std::move(tok));
        continue;
      }
      std::string numStr;
      bool isIntLiteral = true;
      while (i < n && (std::isdigit(static_cast<unsigned char>(src[i])) ||
                       src[i] == '_')) {
        if (src[i] != '_') numStr.push_back(src[i]);
        ++i;
      }
      if (i < n && src[i] == '.') {
        isIntLiteral = false;
        numStr.push_back(src[i++]);
        while (i < n && (std::isdigit(static_cast<unsigned char>(src[i])) ||
                         src[i] == '_')) {
          if (src[i] != '_') numStr.push_back(src[i]);
          ++i;
        }
      }
      if (i < n && (src[i] == 'e' || src[i] == 'E')) {
        isIntLiteral = false;
        numStr.push_back(src[i++]);
        if (i < n && (src[i] == '+' || src[i] == '-')) numStr.push_back(src[i++]);
        while (i < n && (std::isdigit(static_cast<unsigned char>(src[i])) ||
                         src[i] == '_')) {
          if (src[i] != '_') numStr.push_back(src[i]);
          ++i;
        }
      }
      if (isIntLiteral && i < n && src[i] == 'n') {
        ++i;
        tok.kind = TokKind::BigInt;
        tok.text = std::move(numStr);
        out.push_back(std::move(tok));
        continue;
      }
      (void)start;
      tok.kind = TokKind::Number;
      tok.numVal = std::strtod(numStr.c_str(), nullptr);
      out.push_back(std::move(tok));
      continue;
    }

    // Идентификатор или ключевое слово
    if (IsIdentStart(c)) {
      size_t start = i++;
      while (i < n && IsIdentPart(src[i])) ++i;
      std::string_view word = src.substr(start, i - start);
      auto it = kKeywords.find(word);
      if (it != kKeywords.end()) {
        tok.kind = it->second;
      } else {
        tok.kind = TokKind::Ident;
      }
      tok.text.assign(word);
      out.push_back(std::move(tok));
      continue;
    }

    // Многосимвольные и односимвольные операторы
    auto matchStr = [&](std::string_view s) {
      return i + s.size() <= n && src.compare(i, s.size(), s) == 0;
    };

    if (matchStr(">>>=")) { tok.kind = TokKind::UShrEq; i += 4; }
    else if (matchStr("===")) { tok.kind = TokKind::EqEqEq; i += 3; }
    else if (matchStr("!==")) { tok.kind = TokKind::BangEqEq; i += 3; }
    else if (matchStr(">>>")) { tok.kind = TokKind::UShr; i += 3; }
    else if (matchStr("...")) { tok.kind = TokKind::Spread; i += 3; }
    else if (matchStr("**=")) { tok.kind = TokKind::StarStarEq; i += 3; }
    else if (matchStr("&&=")) { tok.kind = TokKind::AmpAmpEq; i += 3; }
    else if (matchStr("||=")) { tok.kind = TokKind::PipePipeEq; i += 3; }
    else if (matchStr("?""?=")) { tok.kind = TokKind::NullishEq; i += 3; }
    else if (matchStr("<<=")) { tok.kind = TokKind::ShlEq; i += 3; }
    else if (matchStr(">>=")) { tok.kind = TokKind::ShrEq; i += 3; }
    else if (matchStr("=>")) { tok.kind = TokKind::Arrow; i += 2; }
    else if (matchStr("==")) { tok.kind = TokKind::EqEq; i += 2; }
    else if (matchStr("!=")) { tok.kind = TokKind::BangEq; i += 2; }
    else if (matchStr("<=")) { tok.kind = TokKind::LtEq; i += 2; }
    else if (matchStr(">=")) { tok.kind = TokKind::GtEq; i += 2; }
    else if (matchStr("&&")) { tok.kind = TokKind::AmpAmp; i += 2; }
    else if (matchStr("||")) { tok.kind = TokKind::PipePipe; i += 2; }
    else if (matchStr("??")) { tok.kind = TokKind::Nullish; i += 2; }
    else if (matchStr("?.") && !(i + 2 < n && std::isdigit(static_cast<unsigned char>(src[i + 2])))) {
      tok.kind = TokKind::OptChain; i += 2;
    }
    else if (matchStr("**")) { tok.kind = TokKind::StarStar; i += 2; }
    else if (matchStr("++")) { tok.kind = TokKind::PlusPlus; i += 2; }
    else if (matchStr("--")) { tok.kind = TokKind::MinusMinus; i += 2; }
    else if (matchStr("<<")) { tok.kind = TokKind::Shl; i += 2; }
    else if (matchStr(">>")) { tok.kind = TokKind::Shr; i += 2; }
    else if (matchStr("+=")) { tok.kind = TokKind::PlusEq; i += 2; }
    else if (matchStr("-=")) { tok.kind = TokKind::MinusEq; i += 2; }
    else if (matchStr("*=")) { tok.kind = TokKind::StarEq; i += 2; }
    else if (matchStr("/=")) { tok.kind = TokKind::SlashEq; i += 2; }
    else if (matchStr("%=")) { tok.kind = TokKind::PercentEq; i += 2; }
    else if (matchStr("&=")) { tok.kind = TokKind::AmpEq; i += 2; }
    else if (matchStr("|=")) { tok.kind = TokKind::PipeEq; i += 2; }
    else if (matchStr("^=")) { tok.kind = TokKind::CaretEq; i += 2; }
    else {
      ++i;
      switch (c) {
        case '(': tok.kind = TokKind::LParen; break;
        case ')': tok.kind = TokKind::RParen; break;
        case '{': tok.kind = TokKind::LBrace; break;
        case '}': tok.kind = TokKind::RBrace; break;
        case '[': tok.kind = TokKind::LBracket; break;
        case ']': tok.kind = TokKind::RBracket; break;
        case ';': tok.kind = TokKind::Semicolon; break;
        case ',': tok.kind = TokKind::Comma; break;
        case '.': tok.kind = TokKind::Dot; break;
        case '?': tok.kind = TokKind::Question; break;
        case ':': tok.kind = TokKind::Colon; break;
        case '+': tok.kind = TokKind::Plus; break;
        case '-': tok.kind = TokKind::Minus; break;
        case '*': tok.kind = TokKind::Star; break;
        case '/': tok.kind = TokKind::Slash; break;
        case '%': tok.kind = TokKind::Percent; break;
        case '=': tok.kind = TokKind::Eq; break;
        case '!': tok.kind = TokKind::Bang; break;
        case '<': tok.kind = TokKind::Lt; break;
        case '>': tok.kind = TokKind::Gt; break;
        case '&': tok.kind = TokKind::Amp; break;
        case '|': tok.kind = TokKind::Pipe; break;
        case '^': tok.kind = TokKind::Caret; break;
        case '~': tok.kind = TokKind::Tilde; break;
        default:
          throw ParseError(std::string("Unexpected character: ") + c, tok.line);
      }
    }
    out.push_back(std::move(tok));
  }

  Token eof;
  eof.kind = TokKind::Eof;
  eof.line = line;
  eof.precededByNewline = true;
  out.push_back(std::move(eof));
  return out;
}

//-----------------------------------------------------------------------------
// Рекурсивно-нисходящий парсер и BytecodeEmitter (однопроходная генерация)
//-----------------------------------------------------------------------------

class Compiler {
 public:
  Compiler(const std::vector<Token>& toks, size_t& pos,
           std::shared_ptr<BytecodeChunk> chunk)
      : mToks(toks), mPos(pos), mChunk(std::move(chunk)) {}

  void compileProgram() {
    bool hasValue = false;
    while (!at(TokKind::Eof)) {
      if (hasValue) {
        mChunk->emit(OpCode::Pop, 0, 0, cur().line);
        hasValue = false;
      }
      hasValue = compileStatement(true);
    }
    if (!hasValue) {
      mChunk->emit(OpCode::PushUndefined, 0, 0, cur().line);
    }
    mChunk->emit(OpCode::Return, 0, 0, cur().line);
  }

  void compileFunctionBody(bool isExprBody) {
    if (isExprBody) {
      compileAssignment();
      mChunk->emit(OpCode::Return, 0, 0, cur().line);
      return;
    }
    expect(TokKind::LBrace);
    while (!at(TokKind::RBrace) && !at(TokKind::Eof)) {
      compileStatement(false);
    }
    expect(TokKind::RBrace);
    mChunk->emit(OpCode::PushUndefined, 0, 0, cur().line);
    mChunk->emit(OpCode::Return, 0, 0, cur().line);
  }

  void compileExpressionPublic() { compileExpression(); }

 private:
  struct LoopCtx {
    int32_t continueTarget{-1};  // -1 если нужно патчить позже (for update)
    std::vector<int32_t> breakJumps;
    std::vector<int32_t> continueJumps;
    bool isSwitch{false};
  };

  const Token& cur() const { return mToks[mPos]; }
  const Token& peek(size_t offset = 1) const {
    return (mPos + offset < mToks.size()) ? mToks[mPos + offset] : mToks.back();
  }
  bool at(TokKind k) const { return cur().kind == k; }
  bool match(TokKind k) {
    if (at(k)) {
      ++mPos;
      return true;
    }
    return false;
  }
  const Token& advance() {
    const Token& t = cur();
    if (mPos + 1 < mToks.size()) ++mPos;
    return t;
  }
  const Token& expect(TokKind k) {
    if (!at(k)) {
      throw ParseError("Unexpected token '" + cur().text + "'", cur().line);
    }
    return advance();
  }
  std::string expectPropertyName() {
    if (at(TokKind::Ident) || at(TokKind::String) || at(TokKind::Number)) {
      const Token& t = advance();
      if (t.kind == TokKind::Number) return Value::Number(t.numVal).toString();
      return t.text;
    }
    // Ключевые слова разрешены как имена свойств после '.' (obj.default, obj.delete и т.д.)
    if (!cur().text.empty()) {
      return advance().text;
    }
    throw ParseError("Expected property name", cur().line);
  }
  void consumeSemicolon() {
    if (match(TokKind::Semicolon)) return;
    if (at(TokKind::RBrace) || at(TokKind::Eof) || cur().precededByNewline) return;
  }

  // Возвращает true, если выражение оставило completion value на стеке (для eval/REPL).
  bool compileStatement(bool keepExprValue) {
    uint32_t ln = cur().line;
    if (match(TokKind::Semicolon)) return false;

    if (at(TokKind::LBrace)) {
      advance();
      mChunk->emit(OpCode::PushScope, 0, 0, ln);
      while (!at(TokKind::RBrace) && !at(TokKind::Eof)) {
        compileStatement(false);
      }
      expect(TokKind::RBrace);
      mChunk->emit(OpCode::PopScope, 0, 0, cur().line);
      return false;
    }

    if (at(TokKind::KwVar) || at(TokKind::KwLet) || at(TokKind::KwConst)) {
      compileVarDecl(false);
      consumeSemicolon();
      return false;
    }

    if (at(TokKind::KwFunction) ||
        (at(TokKind::KwAsync) && peek().kind == TokKind::KwFunction)) {
      bool isAsync = match(TokKind::KwAsync);
      advance();  // function
      bool isGenerator = match(TokKind::Star);
      std::string name = expect(TokKind::Ident).text;
      int32_t fnIdx = compileFunctionProto(name, false, isAsync, isGenerator);
      // Регистрируем hoisting функции в текущем чанке
      mChunk->hoistedFuncs.emplace_back(name, fnIdx);
      mChunk->emit(OpCode::CreateClosure, fnIdx, 0, ln);
      mChunk->emit(OpCode::DeclareVar, mChunk->addString(name), 2, ln);
      return false;
    }

    if (at(TokKind::KwClass)) {
      compileClass(true);
      return false;
    }

    if (match(TokKind::KwIf)) {
      expect(TokKind::LParen);
      compileExpression();
      expect(TokKind::RParen);
      int32_t jFalse = mChunk->emit(OpCode::JumpIfFalse, 0, 0, ln);
      compileStatement(false);
      if (match(TokKind::KwElse)) {
        int32_t jEnd = mChunk->emit(OpCode::Jump, 0, 0, cur().line);
        mChunk->patchJump(jFalse, static_cast<int32_t>(mChunk->code.size()));
        compileStatement(false);
        mChunk->patchJump(jEnd, static_cast<int32_t>(mChunk->code.size()));
      } else {
        mChunk->patchJump(jFalse, static_cast<int32_t>(mChunk->code.size()));
      }
      return false;
    }

    if (match(TokKind::KwWhile)) {
      int32_t loopStart = static_cast<int32_t>(mChunk->code.size());
      mLoops.push_back({loopStart, {}, {}, false});
      expect(TokKind::LParen);
      compileExpression();
      expect(TokKind::RParen);
      int32_t jExit = mChunk->emit(OpCode::JumpIfFalse, 0, 0, ln);
      compileStatement(false);
      mChunk->emit(OpCode::Jump, loopStart, 0, cur().line);
      int32_t afterLoop = static_cast<int32_t>(mChunk->code.size());
      mChunk->patchJump(jExit, afterLoop);
      patchLoopJumps(afterLoop, loopStart);
      mLoops.pop_back();
      return false;
    }

    if (match(TokKind::KwDo)) {
      int32_t bodyStart = static_cast<int32_t>(mChunk->code.size());
      mLoops.push_back({-1, {}, {}, false});
      compileStatement(false);
      int32_t condStart = static_cast<int32_t>(mChunk->code.size());
      expect(TokKind::KwWhile);
      expect(TokKind::LParen);
      compileExpression();
      expect(TokKind::RParen);
      consumeSemicolon();
      mChunk->emit(OpCode::JumpIfTrue, bodyStart, 0, cur().line);
      int32_t afterLoop = static_cast<int32_t>(mChunk->code.size());
      patchLoopJumps(afterLoop, condStart);
      mLoops.pop_back();
      return false;
    }

    if (match(TokKind::KwFor)) {
      compileForStatement(ln);
      return false;
    }

    if (match(TokKind::KwSwitch)) {
      compileSwitchStatement(ln);
      return false;
    }

    if (match(TokKind::KwReturn)) {
      if (at(TokKind::Semicolon) || at(TokKind::RBrace) ||
          at(TokKind::Eof) || cur().precededByNewline) {
        mChunk->emit(OpCode::PushUndefined, 0, 0, ln);
      } else {
        compileExpression();
      }
      consumeSemicolon();
      mChunk->emit(OpCode::Return, 0, 0, ln);
      return false;
    }

    if (match(TokKind::KwThrow)) {
      compileExpression();
      consumeSemicolon();
      mChunk->emit(OpCode::Throw, 0, 0, ln);
      return false;
    }

    if (match(TokKind::KwBreak)) {
      consumeSemicolon();
      if (mLoops.empty()) throw ParseError("'break' outside loop/switch", ln);
      mLoops.back().breakJumps.push_back(mChunk->emit(OpCode::Jump, 0, 0, ln));
      return false;
    }

    if (match(TokKind::KwContinue)) {
      consumeSemicolon();
      int idx = static_cast<int>(mLoops.size()) - 1;
      while (idx >= 0 && mLoops[static_cast<size_t>(idx)].isSwitch) --idx;
      if (idx < 0) throw ParseError("'continue' outside loop", ln);
      auto& lp = mLoops[static_cast<size_t>(idx)];
      if (lp.continueTarget >= 0) {
        mChunk->emit(OpCode::Jump, lp.continueTarget, 0, ln);
      } else {
        lp.continueJumps.push_back(mChunk->emit(OpCode::Jump, 0, 0, ln));
      }
      return false;
    }

    if (match(TokKind::KwTry)) {
      compileTryStatement(ln);
      return false;
    }

    // Обычное выражение-инструкция
    compileExpression();
    consumeSemicolon();
    if (!keepExprValue) {
      mChunk->emit(OpCode::Pop, 0, 0, ln);
      return false;
    }
    return true;
  }

  void patchLoopJumps(int32_t breakTarget, int32_t continueTarget) {
    auto& lp = mLoops.back();
    for (int32_t j : lp.breakJumps) mChunk->patchJump(j, breakTarget);
    for (int32_t j : lp.continueJumps) mChunk->patchJump(j, continueTarget);
  }

  // Деструктурирующее связывание [a, b = 1, ...rest] / {x, y: z} / ident
  // Ожидает исходное значение на вершине стека и снимает его.
  void compileBindingPattern(uint8_t declFlags, bool isDeclaration) {
    uint32_t ln = cur().line;
    if (at(TokKind::Ident)) {
      std::string name = advance().text;
      if (isDeclaration) {
        if (declFlags == 2) mChunk->hoistedVars.push_back(name);
        mChunk->emit(OpCode::DeclareVar, mChunk->addString(name), declFlags, ln);
      } else {
        mChunk->emit(OpCode::SetVar, mChunk->addString(name), 0, ln);
        mChunk->emit(OpCode::Pop, 0, 0, ln);
      }
      return;
    }
    if (match(TokKind::LBracket)) {
      // Значение-итерируемый объект на стеке; приводим к массиву (поддержка генераторов, Set и др.)
      mChunk->emit(OpCode::ToArrayIter, 0, 0, ln);
      std::string tmp = "__arr_" + std::to_string(mTempCounter++);
      mChunk->emit(OpCode::DeclareVar, mChunk->addString(tmp), 0, ln);
      int32_t idx = 0;
      while (!at(TokKind::RBracket) && !at(TokKind::Eof)) {
        if (match(TokKind::Comma)) {
          ++idx;
          continue;
        }
        if (match(TokKind::Spread)) {
          // tmp.slice(idx)
          mChunk->emit(OpCode::GetVar, mChunk->addString(tmp), 0, ln);
          mChunk->emit(OpCode::Dup, 0, 0, ln);
          mChunk->emit(OpCode::GetProp, mChunk->addString("slice"), 0, ln);
          mChunk->emit(OpCode::PushConst, mChunk->addConst(Value::Number(idx)), 0, ln);
          mChunk->emit(OpCode::CallMethod, 1, 0, ln);
          compileBindingPattern(declFlags, isDeclaration);
          break;
        }
        mChunk->emit(OpCode::GetVar, mChunk->addString(tmp), 0, ln);
        mChunk->emit(OpCode::PushConst, mChunk->addConst(Value::Number(idx)), 0, ln);
        mChunk->emit(OpCode::GetElem, 0, 0, ln);
        // Значение по умолчанию (= expr)
        size_t savePos = mPos;
        if (at(TokKind::Ident) && peek().kind == TokKind::Eq) {
          std::string nm = advance().text;
          advance();  // '='
          int32_t jNotUndef = mChunk->emit(OpCode::JumpIfNotNullishKeep, 0, 0, ln);
          mChunk->emit(OpCode::Pop, 0, 0, ln);
          compileAssignment();
          mChunk->patchJump(jNotUndef, static_cast<int32_t>(mChunk->code.size()));
          if (isDeclaration) {
            if (declFlags == 2) mChunk->hoistedVars.push_back(nm);
            mChunk->emit(OpCode::DeclareVar, mChunk->addString(nm), declFlags, ln);
          } else {
            mChunk->emit(OpCode::SetVar, mChunk->addString(nm), 0, ln);
            mChunk->emit(OpCode::Pop, 0, 0, ln);
          }
        } else {
          mPos = savePos;
          compileBindingPattern(declFlags, isDeclaration);
        }
        ++idx;
        if (!match(TokKind::Comma)) break;
      }
      expect(TokKind::RBracket);
      return;
    }
    if (match(TokKind::LBrace)) {
      std::string tmp = "__obj_" + std::to_string(mTempCounter++);
      mChunk->emit(OpCode::DeclareVar, mChunk->addString(tmp), 0, ln);
      while (!at(TokKind::RBrace) && !at(TokKind::Eof)) {
        std::string prop = expectPropertyName();
        mChunk->emit(OpCode::GetVar, mChunk->addString(tmp), 0, ln);
        mChunk->emit(OpCode::GetProp, mChunk->addString(prop), 0, ln);
        if (match(TokKind::Colon)) {
          size_t savePos = mPos;
          if (at(TokKind::Ident) && peek().kind == TokKind::Eq) {
            std::string nm = advance().text;
            advance();
            int32_t jOk = mChunk->emit(OpCode::JumpIfNotNullishKeep, 0, 0, ln);
            mChunk->emit(OpCode::Pop, 0, 0, ln);
            compileAssignment();
            mChunk->patchJump(jOk, static_cast<int32_t>(mChunk->code.size()));
            if (isDeclaration) {
              if (declFlags == 2) mChunk->hoistedVars.push_back(nm);
              mChunk->emit(OpCode::DeclareVar, mChunk->addString(nm), declFlags, ln);
            } else {
              mChunk->emit(OpCode::SetVar, mChunk->addString(nm), 0, ln);
              mChunk->emit(OpCode::Pop, 0, 0, ln);
            }
          } else {
            mPos = savePos;
            compileBindingPattern(declFlags, isDeclaration);
          }
        } else {
          if (match(TokKind::Eq)) {
            int32_t jOk = mChunk->emit(OpCode::JumpIfNotNullishKeep, 0, 0, ln);
            mChunk->emit(OpCode::Pop, 0, 0, ln);
            compileAssignment();
            mChunk->patchJump(jOk, static_cast<int32_t>(mChunk->code.size()));
          }
          if (isDeclaration) {
            if (declFlags == 2) mChunk->hoistedVars.push_back(prop);
            mChunk->emit(OpCode::DeclareVar, mChunk->addString(prop), declFlags, ln);
          } else {
            mChunk->emit(OpCode::SetVar, mChunk->addString(prop), 0, ln);
            mChunk->emit(OpCode::Pop, 0, 0, ln);
          }
        }
        if (!match(TokKind::Comma)) break;
      }
      expect(TokKind::RBrace);
      return;
    }
    throw ParseError("Invalid destructuring binding pattern", ln);
  }

  void compileVarDecl(bool inForInit) {
    uint8_t flags = 0;  // 0=let, 1=const, 2=var
    if (match(TokKind::KwConst)) flags = 1;
    else if (match(TokKind::KwVar)) flags = 2;
    else expect(TokKind::KwLet);

    do {
      uint32_t ln = cur().line;
      if (at(TokKind::LBracket) || at(TokKind::LBrace)) {
        // Сначала запомним позицию паттерна, потом скомпилируем RHS!
        size_t patStart = mPos;
        skipPattern();
        expect(TokKind::Eq);
        compileAssignment();
        size_t afterRhs = mPos;
        mPos = patStart;
        compileBindingPattern(flags, true);
        mPos = afterRhs;
      } else {
        std::string name = expect(TokKind::Ident).text;
        if (flags == 2) mChunk->hoistedVars.push_back(name);
        if (match(TokKind::Eq)) {
          compileAssignment();
        } else {
          mChunk->emit(OpCode::PushUndefined, 0, 0, ln);
        }
        mChunk->emit(OpCode::DeclareVar, mChunk->addString(name), flags, ln);
      }
    } while (!inForInit ? match(TokKind::Comma) : match(TokKind::Comma));
  }

  void skipPattern() {
    if (at(TokKind::LBracket) || at(TokKind::LBrace)) {
      TokKind open = cur().kind;
      TokKind close = (open == TokKind::LBracket) ? TokKind::RBracket : TokKind::RBrace;
      int depth = 0;
      do {
        if (at(open)) ++depth;
        else if (at(close)) --depth;
        advance();
      } while (depth > 0 && !at(TokKind::Eof));
    } else {
      advance();
    }
  }

  void compileForStatement(uint32_t ln) {
    expect(TokKind::LParen);
    mChunk->emit(OpCode::PushScope, 0, 0, ln);

    // Определяем, является ли цикл for..of / for..in (включая деструктуризацию [k, v] / {a, b})
    size_t savePos = mPos;
    bool isForOfIn = false;
    bool isForIn = false;
    uint8_t declFlags = 0;
    bool hasDecl = false;
    size_t patternStart = 0;

    if (at(TokKind::KwLet) || at(TokKind::KwConst) || at(TokKind::KwVar)) {
      hasDecl = true;
      if (at(TokKind::KwConst)) declFlags = 1;
      else if (at(TokKind::KwVar)) declFlags = 2;
      advance();
    }
    if (at(TokKind::Ident) || at(TokKind::LBracket) || at(TokKind::LBrace)) {
      patternStart = mPos;
      skipPattern();
      if (at(TokKind::KwOf) || at(TokKind::KwIn)) {
        isForIn = at(TokKind::KwIn);
        advance();  // 'of' / 'in'
        isForOfIn = true;
      } else {
        mPos = savePos;
      }
    } else {
      mPos = savePos;
    }

    if (isForOfIn) {
      compileExpression();
      expect(TokKind::RParen);
      size_t bodyStartPos = mPos;
      mChunk->emit(isForIn ? OpCode::GetKeysArray : OpCode::ToArrayIter, 0, 0, ln);
      std::string arrVar = "__iter_" + std::to_string(mTempCounter++);
      std::string idxVar = "__idx_" + std::to_string(mTempCounter++);
      mChunk->emit(OpCode::DeclareVar, mChunk->addString(arrVar), 0, ln);
      mChunk->emit(OpCode::PushConst, mChunk->addConst(Value::Number(0)), 0, ln);
      mChunk->emit(OpCode::DeclareVar, mChunk->addString(idxVar), 0, ln);

      int32_t condIp = static_cast<int32_t>(mChunk->code.size());
      mChunk->emit(OpCode::GetVar, mChunk->addString(idxVar), 0, ln);
      mChunk->emit(OpCode::GetVar, mChunk->addString(arrVar), 0, ln);
      mChunk->emit(OpCode::GetProp, mChunk->addString("length"), 0, ln);
      mChunk->emit(OpCode::Lt, 0, 0, ln);
      int32_t jExit = mChunk->emit(OpCode::JumpIfFalse, 0, 0, ln);

      mChunk->emit(OpCode::PushScope, 0, 0, ln);
      mChunk->emit(OpCode::GetVar, mChunk->addString(arrVar), 0, ln);
      mChunk->emit(OpCode::GetVar, mChunk->addString(idxVar), 0, ln);
      mChunk->emit(OpCode::GetElem, 0, 0, ln);
      mPos = patternStart;
      compileBindingPattern(declFlags, hasDecl);
      mPos = bodyStartPos;

      mLoops.push_back({-1, {}, {}, false});
      compileStatement(false);
      mChunk->emit(OpCode::PopScope, 0, 0, ln);

      int32_t stepIp = static_cast<int32_t>(mChunk->code.size());
      mChunk->emit(OpCode::GetVar, mChunk->addString(idxVar), 0, ln);
      mChunk->emit(OpCode::PushConst, mChunk->addConst(Value::Number(1)), 0, ln);
      mChunk->emit(OpCode::Add, 0, 0, ln);
      mChunk->emit(OpCode::SetVar, mChunk->addString(idxVar), 0, ln);
      mChunk->emit(OpCode::Pop, 0, 0, ln);
      mChunk->emit(OpCode::Jump, condIp, 0, ln);

      int32_t afterLoop = static_cast<int32_t>(mChunk->code.size());
      mChunk->patchJump(jExit, afterLoop);
      patchLoopJumps(afterLoop, stepIp);
      mLoops.pop_back();
      mChunk->emit(OpCode::PopScope, 0, 0, ln);
      return;
    }

    // Обычный for (init; cond; update) body
    if (!at(TokKind::Semicolon)) {
      if (at(TokKind::KwLet) || at(TokKind::KwConst) || at(TokKind::KwVar)) {
        compileVarDecl(true);
      } else {
        compileExpression();
        mChunk->emit(OpCode::Pop, 0, 0, ln);
      }
    }
    expect(TokKind::Semicolon);

    int32_t condIp = static_cast<int32_t>(mChunk->code.size());
    int32_t jExit = -1;
    if (!at(TokKind::Semicolon)) {
      compileExpression();
      jExit = mChunk->emit(OpCode::JumpIfFalse, 0, 0, ln);
    }
    expect(TokKind::Semicolon);

    int32_t jBody = mChunk->emit(OpCode::Jump, 0, 0, ln);
    int32_t updateIp = static_cast<int32_t>(mChunk->code.size());
    if (!at(TokKind::RParen)) {
      compileExpression();
      mChunk->emit(OpCode::Pop, 0, 0, ln);
    }
    expect(TokKind::RParen);
    mChunk->emit(OpCode::Jump, condIp, 0, ln);

    mChunk->patchJump(jBody, static_cast<int32_t>(mChunk->code.size()));
    mLoops.push_back({updateIp, {}, {}, false});
    compileStatement(false);
    mChunk->emit(OpCode::Jump, updateIp, 0, cur().line);

    int32_t afterLoop = static_cast<int32_t>(mChunk->code.size());
    if (jExit >= 0) mChunk->patchJump(jExit, afterLoop);
    patchLoopJumps(afterLoop, updateIp);
    mLoops.pop_back();
    mChunk->emit(OpCode::PopScope, 0, 0, ln);
  }

  void compileSwitchStatement(uint32_t ln) {
    expect(TokKind::LParen);
    compileExpression();
    expect(TokKind::RParen);
    expect(TokKind::LBrace);

    std::string discVar = "__sw_" + std::to_string(mTempCounter++);
    mChunk->emit(OpCode::PushScope, 0, 0, ln);
    mChunk->emit(OpCode::DeclareVar, mChunk->addString(discVar), 0, ln);

    mLoops.push_back({-1, {}, {}, true});

    std::vector<int32_t> pendingFallthrough;
    int32_t prevCaseMismatch = -1;
    int32_t defaultStart = -1;
    std::vector<int32_t> caseStarts;

    while (!at(TokKind::RBrace) && !at(TokKind::Eof)) {
      if (match(TokKind::KwCase)) {
        int32_t jSkipBody = -1;
        if (!pendingFallthrough.empty() || prevCaseMismatch >= 0) {
          jSkipBody = mChunk->emit(OpCode::Jump, 0, 0, cur().line);
        }
        if (prevCaseMismatch >= 0) {
          mChunk->patchJump(prevCaseMismatch,
                            static_cast<int32_t>(mChunk->code.size()));
          prevCaseMismatch = -1;
        }
        mChunk->emit(OpCode::GetVar, mChunk->addString(discVar), 0, cur().line);
        compileExpression();
        expect(TokKind::Colon);
        mChunk->emit(OpCode::StrictEq, 0, 0, cur().line);
        prevCaseMismatch = mChunk->emit(OpCode::JumpIfFalse, 0, 0, cur().line);
        if (jSkipBody >= 0) {
          mChunk->patchJump(jSkipBody, static_cast<int32_t>(mChunk->code.size()));
        }
        for (int32_t f : pendingFallthrough) {
          mChunk->patchJump(f, static_cast<int32_t>(mChunk->code.size()));
        }
        pendingFallthrough.clear();
        while (!at(TokKind::KwCase) && !at(TokKind::KwDefault) &&
               !at(TokKind::RBrace) && !at(TokKind::Eof)) {
          compileStatement(false);
        }
        pendingFallthrough.push_back(mChunk->emit(OpCode::Jump, 0, 0, cur().line));
      } else if (match(TokKind::KwDefault)) {
        expect(TokKind::Colon);
        if (prevCaseMismatch >= 0) {
          mChunk->patchJump(prevCaseMismatch,
                            static_cast<int32_t>(mChunk->code.size()));
          prevCaseMismatch = -1;
        }
        defaultStart = static_cast<int32_t>(mChunk->code.size());
        for (int32_t f : pendingFallthrough) {
          mChunk->patchJump(f, defaultStart);
        }
        pendingFallthrough.clear();
        while (!at(TokKind::KwCase) && !at(TokKind::KwDefault) &&
               !at(TokKind::RBrace) && !at(TokKind::Eof)) {
          compileStatement(false);
        }
      } else {
        throw ParseError("Expected 'case' or 'default' in switch", cur().line);
      }
    }
    expect(TokKind::RBrace);
    (void)caseStarts;
    int32_t afterSwitch = static_cast<int32_t>(mChunk->code.size());
    if (prevCaseMismatch >= 0) {
      mChunk->patchJump(prevCaseMismatch,
                        defaultStart >= 0 ? defaultStart : afterSwitch);
    }
    for (int32_t f : pendingFallthrough) mChunk->patchJump(f, afterSwitch);
    patchLoopJumps(afterSwitch, -1);
    mLoops.pop_back();
    mChunk->emit(OpCode::PopScope, 0, 0, ln);
  }

  void compileTryStatement(uint32_t ln) {
    int32_t pushTry = mChunk->emit(OpCode::PushTry, 0, 0, ln);
    compileStatement(false);
    mChunk->emit(OpCode::PopTry, 0, 0, cur().line);
    int32_t jAfterCatch = mChunk->emit(OpCode::Jump, 0, 0, cur().line);

    int32_t catchIp = static_cast<int32_t>(mChunk->code.size());
    mChunk->patchJump(pushTry, catchIp);

    if (match(TokKind::KwCatch)) {
      mChunk->emit(OpCode::PushScope, 0, 0, cur().line);
      if (match(TokKind::LParen)) {
        std::string errName = expect(TokKind::Ident).text;
        expect(TokKind::RParen);
        mChunk->emit(OpCode::DeclareVar, mChunk->addString(errName), 0, cur().line);
      } else {
        mChunk->emit(OpCode::Pop, 0, 0, cur().line);
      }
      compileStatement(false);
      mChunk->emit(OpCode::PopScope, 0, 0, cur().line);
    } else {
      mChunk->emit(OpCode::Pop, 0, 0, cur().line);
    }
    mChunk->patchJump(jAfterCatch, static_cast<int32_t>(mChunk->code.size()));

    if (match(TokKind::KwFinally)) {
      compileStatement(false);
    }
  }

  //---------------------------------------------------------------------------
  // Выражения (по таблице приоритетов ES2023)
  //---------------------------------------------------------------------------

  void compileExpression() {
    compileAssignment();
    while (match(TokKind::Comma)) {
      mChunk->emit(OpCode::Pop, 0, 0, cur().line);
      compileAssignment();
    }
  }

  bool isArrowLookahead() const {
    if (at(TokKind::Ident) && peek().kind == TokKind::Arrow) return true;
    if (at(TokKind::KwAsync)) {
      if (peek().kind == TokKind::Ident && peek(2).kind == TokKind::Arrow) {
        return true;
      }
      if (peek().kind == TokKind::LParen) {
        size_t p = mPos + 1;
        int depth = 0;
        while (p < mToks.size()) {
          if (mToks[p].kind == TokKind::LParen) ++depth;
          else if (mToks[p].kind == TokKind::RParen) {
            if (--depth == 0) {
              return p + 1 < mToks.size() && mToks[p + 1].kind == TokKind::Arrow;
            }
          }
          ++p;
        }
      }
    }
    if (!at(TokKind::LParen)) return false;
    size_t p = mPos;
    int depth = 0;
    while (p < mToks.size()) {
      if (mToks[p].kind == TokKind::LParen) ++depth;
      else if (mToks[p].kind == TokKind::RParen) {
        if (--depth == 0) {
          return p + 1 < mToks.size() && mToks[p + 1].kind == TokKind::Arrow;
        }
      }
      ++p;
    }
    return false;
  }

  void compileArrowFunction() {
    uint32_t ln = cur().line;
    bool isAsync = match(TokKind::KwAsync);
    std::vector<std::string> params;
    std::string restParam;
    std::vector<std::pair<std::string, size_t>> defaultExprStarts;
    (void)defaultExprStarts;

    auto fnChunk = std::make_shared<BytecodeChunk>();
    if (at(TokKind::Ident)) {
      params.push_back(advance().text);
    } else {
      expect(TokKind::LParen);
      parseParamList(params, restParam, fnChunk);
      expect(TokKind::RParen);
    }
    expect(TokKind::Arrow);

    Compiler sub(mToks, mPos, fnChunk);
    sub.compileFunctionBody(!at(TokKind::LBrace));

    int32_t fnIdx = static_cast<int32_t>(mChunk->functions.size());
    mChunk->functions.push_back(
        {"", std::move(params), std::move(restParam), true, isAsync, false, fnChunk});
    mChunk->emit(OpCode::CreateClosure, fnIdx, 0, ln);
  }

  void parseParamList(std::vector<std::string>& params, std::string& restParam,
                      std::shared_ptr<BytecodeChunk>& fnChunk) {
    while (!at(TokKind::RParen) && !at(TokKind::Eof)) {
      if (match(TokKind::Spread)) {
        restParam = expect(TokKind::Ident).text;
        break;
      }
      // Поддержка деструктурирующих параметров ({ a, b = 1 } = {}) и ([x, y] = [])
      if (at(TokKind::LBrace) || at(TokKind::LBracket)) {
        uint32_t ln = cur().line;
        std::string synth = "__param_" + std::to_string(params.size());
        params.push_back(synth);

        // Находим позицию сразу за парной закрывающей скобкой паттерна
        TokKind openK = cur().kind;
        TokKind closeK = (openK == TokKind::LBrace) ? TokKind::RBrace : TokKind::RBracket;
        size_t scan = mPos;
        int depth = 0;
        while (scan < mToks.size()) {
          if (mToks[scan].kind == openK) ++depth;
          else if (mToks[scan].kind == closeK) {
            if (--depth == 0) {
              ++scan;
              break;
            }
          }
          ++scan;
        }

        fnChunk->emit(OpCode::GetVar, fnChunk->addString(synth), 0, ln);
        size_t afterParamPos = scan;
        if (scan < mToks.size() && mToks[scan].kind == TokKind::Eq) {
          int32_t jNotUndef = fnChunk->emit(OpCode::JumpIfNotNullishKeep, 0, 0, ln);
          fnChunk->emit(OpCode::Pop, 0, 0, ln);
          size_t defPos = scan + 1;
          Compiler defSub(mToks, defPos, fnChunk);
          defSub.compileAssignment();
          afterParamPos = defPos;
          fnChunk->patchJump(jNotUndef, static_cast<int32_t>(fnChunk->code.size()));
        }
        Compiler patSub(mToks, mPos, fnChunk);
        patSub.compileBindingPattern(0, true);
        mPos = afterParamPos;
        if (!match(TokKind::Comma)) break;
        continue;
      }
      std::string pName = expect(TokKind::Ident).text;
      params.push_back(pName);
      if (match(TokKind::Eq)) {
        // Если параметр undefined, вычисляем значение по умолчанию в теле функции
        uint32_t ln = cur().line;
        fnChunk->emit(OpCode::GetVar, fnChunk->addString(pName), 0, ln);
        int32_t jNotUndef = fnChunk->emit(OpCode::JumpIfNotNullishKeep, 0, 0, ln);
        fnChunk->emit(OpCode::Pop, 0, 0, ln);
        Compiler sub(mToks, mPos, fnChunk);
        sub.compileAssignment();
        fnChunk->emit(OpCode::SetVar, fnChunk->addString(pName), 0, ln);
        fnChunk->patchJump(jNotUndef, static_cast<int32_t>(fnChunk->code.size()));
        fnChunk->emit(OpCode::Pop, 0, 0, ln);
      }
      if (!match(TokKind::Comma)) break;
    }
  }

  int32_t compileFunctionProto(const std::string& name, bool isArrow,
                               bool isAsync, bool isGenerator = false) {
    auto fnChunk = std::make_shared<BytecodeChunk>();
    std::vector<std::string> params;
    std::string restParam;
    expect(TokKind::LParen);
    parseParamList(params, restParam, fnChunk);
    expect(TokKind::RParen);

    Compiler sub(mToks, mPos, fnChunk);
    sub.compileFunctionBody(false);

    int32_t fnIdx = static_cast<int32_t>(mChunk->functions.size());
    mChunk->functions.push_back({name, std::move(params), std::move(restParam),
                                 isArrow, isAsync, isGenerator, fnChunk});
    return fnIdx;
  }

  void compileClass(bool isStatement) {
    uint32_t ln = cur().line;
    expect(TokKind::KwClass);
    std::string name;
    if (at(TokKind::Ident)) name = advance().text;

    bool hasSuper = false;
    if (match(TokKind::KwExtends)) {
      hasSuper = true;
      compileCallOrMember();
    }

    expect(TokKind::LBrace);
    struct MethodSpec {
      std::string key;
      int32_t fnIdx;
      bool isStatic;
      bool isGetter;
      bool isSetter;
    };
    int32_t ctorIdx = -1;
    std::vector<MethodSpec> methods;

    while (!at(TokKind::RBrace) && !at(TokKind::Eof)) {
      if (match(TokKind::Semicolon)) continue;
      bool isStatic = match(TokKind::KwStatic);
      bool isAsync = match(TokKind::KwAsync);
      bool isGenerator = match(TokKind::Star);
      bool isGetter = false;
      bool isSetter = false;
      if (!isGenerator && at(TokKind::Ident) && cur().text == "get" && peek().kind != TokKind::LParen) {
        isGetter = true;
        advance();
      } else if (!isGenerator && at(TokKind::Ident) && cur().text == "set" && peek().kind != TokKind::LParen) {
        isSetter = true;
        advance();
      }
      std::string mName = expectPropertyName();
      int32_t fnIdx = compileFunctionProto(mName, false, isAsync, isGenerator);
      if (!isStatic && !isGetter && !isSetter && !isGenerator && mName == "constructor") {
        ctorIdx = fnIdx;
      } else {
        methods.push_back({mName, fnIdx, isStatic, isGetter, isSetter});
      }
    }
    expect(TokKind::RBrace);

    if (ctorIdx < 0) {
      auto defaultCtor = std::make_shared<BytecodeChunk>();
      defaultCtor->emit(OpCode::PushUndefined, 0, 0, ln);
      defaultCtor->emit(OpCode::Return, 0, 0, ln);
      ctorIdx = static_cast<int32_t>(mChunk->functions.size());
      mChunk->functions.push_back({name, {}, "", false, false, false, defaultCtor});
    }

    mChunk->emit(OpCode::CreateClosure, ctorIdx, 0, ln);
    mChunk->emit(OpCode::CreateClass, mChunk->addString(name),
                 hasSuper ? 1 : 0, ln);

    for (const auto& m : methods) {
      mChunk->emit(OpCode::Dup, 0, 0, ln);
      if (!m.isStatic) {
        mChunk->emit(OpCode::GetProp, mChunk->addString("prototype"), 0, ln);
      }
      mChunk->emit(OpCode::CreateClosure, m.fnIdx, 0, ln);
      OpCode op = m.isGetter   ? OpCode::DefineGetter
                  : m.isSetter ? OpCode::DefineSetter
                               : OpCode::DefineMethod;
      mChunk->emit(op, mChunk->addString(m.key), 0, ln);
      mChunk->emit(OpCode::Pop, 0, 0, ln);
    }

    if (isStatement && !name.empty()) {
      mChunk->emit(OpCode::DeclareVar, mChunk->addString(name), 0, ln);
    }
  }

  static bool IsAssignOp(TokKind k) {
    switch (k) {
      case TokKind::Eq:
      case TokKind::PlusEq:
      case TokKind::MinusEq:
      case TokKind::StarEq:
      case TokKind::SlashEq:
      case TokKind::PercentEq:
      case TokKind::StarStarEq:
      case TokKind::AmpEq:
      case TokKind::PipeEq:
      case TokKind::CaretEq:
      case TokKind::ShlEq:
      case TokKind::ShrEq:
      case TokKind::UShrEq:
      case TokKind::AmpAmpEq:
      case TokKind::PipePipeEq:
      case TokKind::NullishEq:
        return true;
      default:
        return false;
    }
  }

  static OpCode CompoundBinOp(TokKind k) {
    switch (k) {
      case TokKind::PlusEq: return OpCode::Add;
      case TokKind::MinusEq: return OpCode::Sub;
      case TokKind::StarEq: return OpCode::Mul;
      case TokKind::SlashEq: return OpCode::Div;
      case TokKind::PercentEq: return OpCode::Mod;
      case TokKind::StarStarEq: return OpCode::Pow;
      case TokKind::AmpEq: return OpCode::BitAnd;
      case TokKind::PipeEq: return OpCode::BitOr;
      case TokKind::CaretEq: return OpCode::BitXor;
      case TokKind::ShlEq: return OpCode::Shl;
      case TokKind::ShrEq: return OpCode::Shr;
      case TokKind::UShrEq: return OpCode::UShr;
      default: return OpCode::Nop;
    }
  }

  void compileAssignment() {
    if (match(TokKind::KwYield)) {
      uint32_t ln = mToks[mPos - 1].line;
      if (match(TokKind::Star)) {
        compileAssignment();
        mChunk->emit(OpCode::YieldStar, 0, 0, ln);
        return;
      }
      if (at(TokKind::Semicolon) || at(TokKind::RBrace) || at(TokKind::RParen) ||
          at(TokKind::RBracket) || at(TokKind::Comma) || at(TokKind::Colon) ||
          at(TokKind::Eof) || cur().precededByNewline) {
        mChunk->emit(OpCode::PushUndefined, 0, 0, ln);
      } else {
        compileAssignment();
      }
      mChunk->emit(OpCode::Yield, 0, 0, ln);
      return;
    }

    if (isArrowLookahead()) {
      compileArrowFunction();
      return;
    }

    // Проверяем присваивание в идентификатор: x = expr, x += expr
    if (at(TokKind::Ident) && IsAssignOp(peek().kind)) {
      uint32_t ln = cur().line;
      std::string name = advance().text;
      TokKind op = advance().kind;
      int32_t nameIdx = mChunk->addString(name);
      if (op == TokKind::Eq) {
        compileAssignment();
        mChunk->emit(OpCode::SetVar, nameIdx, 0, ln);
      } else if (op == TokKind::AmpAmpEq || op == TokKind::PipePipeEq ||
                 op == TokKind::NullishEq) {
        mChunk->emit(OpCode::GetVar, nameIdx, 0, ln);
        OpCode jmp = (op == TokKind::AmpAmpEq)    ? OpCode::JumpIfFalseKeep
                     : (op == TokKind::PipePipeEq) ? OpCode::JumpIfTrueKeep
                                                   : OpCode::JumpIfNotNullishKeep;
        int32_t jSkip = mChunk->emit(jmp, 0, 0, ln);
        mChunk->emit(OpCode::Pop, 0, 0, ln);
        compileAssignment();
        mChunk->emit(OpCode::SetVar, nameIdx, 0, ln);
        mChunk->patchJump(jSkip, static_cast<int32_t>(mChunk->code.size()));
      } else {
        mChunk->emit(OpCode::GetVar, nameIdx, 0, ln);
        compileAssignment();
        mChunk->emit(CompoundBinOp(op), 0, 0, ln);
        mChunk->emit(OpCode::SetVar, nameIdx, 0, ln);
      }
      return;
    }

    // Проверяем деструктурирующее присваивание [a, b] = expr
    if (at(TokKind::LBracket)) {
      size_t save = mPos;
      skipPattern();
      bool isDestruct = at(TokKind::Eq);
      mPos = save;
      if (isDestruct) {
        size_t patStart = mPos;
        skipPattern();
        expect(TokKind::Eq);
        compileAssignment();
        mChunk->emit(OpCode::Dup, 0, 0, cur().line);
        size_t afterRhs = mPos;
        mPos = patStart;
        compileBindingPattern(0, false);
        mPos = afterRhs;
        return;
      }
    }

    // Разбираем левую часть (включая obj.prop = val и arr[i] = val)
    size_t codeStart = mChunk->code.size();
    compileConditional();
    if (IsAssignOp(cur().kind)) {
      uint32_t ln = cur().line;
      TokKind op = advance().kind;
      // Превращаем последний GetProp/GetElem в SetProp/SetElem!
      if (mChunk->code.size() > codeStart &&
          mChunk->code.back().op == OpCode::GetProp) {
        int32_t keyIdx = mChunk->code.back().operand;
        mChunk->code.pop_back();
        if (op == TokKind::Eq) {
          compileAssignment();
          mChunk->emit(OpCode::SetProp, keyIdx, 0, ln);
        } else {
          mChunk->emit(OpCode::Dup, 0, 0, ln);
          mChunk->emit(OpCode::GetProp, keyIdx, 0, ln);
          compileAssignment();
          mChunk->emit(CompoundBinOp(op), 0, 0, ln);
          mChunk->emit(OpCode::SetProp, keyIdx, 0, ln);
        }
        return;
      }
      if (mChunk->code.size() > codeStart &&
          mChunk->code.back().op == OpCode::GetElem) {
        mChunk->code.pop_back();
        if (op == TokKind::Eq) {
          compileAssignment();
          mChunk->emit(OpCode::SetElem, 0, 0, ln);
        } else {
          // Стек: obj, key -> сохраним в temp-переменные
          std::string kTmp = "__k_" + std::to_string(mTempCounter++);
          std::string oTmp = "__o_" + std::to_string(mTempCounter++);
          mChunk->emit(OpCode::DeclareVar, mChunk->addString(kTmp), 0, ln);
          mChunk->emit(OpCode::DeclareVar, mChunk->addString(oTmp), 0, ln);
          mChunk->emit(OpCode::GetVar, mChunk->addString(oTmp), 0, ln);
          mChunk->emit(OpCode::GetVar, mChunk->addString(kTmp), 0, ln);
          mChunk->emit(OpCode::GetVar, mChunk->addString(oTmp), 0, ln);
          mChunk->emit(OpCode::GetVar, mChunk->addString(kTmp), 0, ln);
          mChunk->emit(OpCode::GetElem, 0, 0, ln);
          compileAssignment();
          mChunk->emit(CompoundBinOp(op), 0, 0, ln);
          mChunk->emit(OpCode::SetElem, 0, 0, ln);
        }
        return;
      }
      throw ParseError("Invalid left-hand side in assignment", ln);
    }
  }

  void compileConditional() {
    compileNullish();
    if (match(TokKind::Question)) {
      uint32_t ln = cur().line;
      int32_t jFalse = mChunk->emit(OpCode::JumpIfFalse, 0, 0, ln);
      compileAssignment();
      expect(TokKind::Colon);
      int32_t jEnd = mChunk->emit(OpCode::Jump, 0, 0, cur().line);
      mChunk->patchJump(jFalse, static_cast<int32_t>(mChunk->code.size()));
      compileAssignment();
      mChunk->patchJump(jEnd, static_cast<int32_t>(mChunk->code.size()));
    }
  }

  void compileNullish() {
    compileLogicalOr();
    while (match(TokKind::Nullish)) {
      int32_t j = mChunk->emit(OpCode::JumpIfNotNullishKeep, 0, 0, cur().line);
      mChunk->emit(OpCode::Pop, 0, 0, cur().line);
      compileLogicalOr();
      mChunk->patchJump(j, static_cast<int32_t>(mChunk->code.size()));
    }
  }

  void compileLogicalOr() {
    compileLogicalAnd();
    while (match(TokKind::PipePipe)) {
      int32_t j = mChunk->emit(OpCode::JumpIfTrueKeep, 0, 0, cur().line);
      mChunk->emit(OpCode::Pop, 0, 0, cur().line);
      compileLogicalAnd();
      mChunk->patchJump(j, static_cast<int32_t>(mChunk->code.size()));
    }
  }

  void compileLogicalAnd() {
    compileBitOr();
    while (match(TokKind::AmpAmp)) {
      int32_t j = mChunk->emit(OpCode::JumpIfFalseKeep, 0, 0, cur().line);
      mChunk->emit(OpCode::Pop, 0, 0, cur().line);
      compileBitOr();
      mChunk->patchJump(j, static_cast<int32_t>(mChunk->code.size()));
    }
  }

  void compileBitOr() {
    compileBitXor();
    while (match(TokKind::Pipe)) {
      compileBitXor();
      mChunk->emit(OpCode::BitOr, 0, 0, cur().line);
    }
  }

  void compileBitXor() {
    compileBitAnd();
    while (match(TokKind::Caret)) {
      compileBitAnd();
      mChunk->emit(OpCode::BitXor, 0, 0, cur().line);
    }
  }

  void compileBitAnd() {
    compileEquality();
    while (match(TokKind::Amp)) {
      compileEquality();
      mChunk->emit(OpCode::BitAnd, 0, 0, cur().line);
    }
  }

  void compileEquality() {
    compileRelational();
    while (at(TokKind::EqEq) || at(TokKind::BangEq) ||
           at(TokKind::EqEqEq) || at(TokKind::BangEqEq)) {
      TokKind k = advance().kind;
      compileRelational();
      OpCode op = (k == TokKind::EqEq)     ? OpCode::Eq
                  : (k == TokKind::BangEq) ? OpCode::Neq
                  : (k == TokKind::EqEqEq) ? OpCode::StrictEq
                                           : OpCode::StrictNeq;
      mChunk->emit(op, 0, 0, cur().line);
    }
  }

  void compileRelational() {
    compileShift();
    while (at(TokKind::Lt) || at(TokKind::LtEq) || at(TokKind::Gt) ||
           at(TokKind::GtEq) || at(TokKind::KwIn) || at(TokKind::KwInstanceof)) {
      TokKind k = advance().kind;
      compileShift();
      OpCode op = (k == TokKind::Lt)           ? OpCode::Lt
                  : (k == TokKind::LtEq)       ? OpCode::Lte
                  : (k == TokKind::Gt)         ? OpCode::Gt
                  : (k == TokKind::GtEq)       ? OpCode::Gte
                  : (k == TokKind::KwIn)       ? OpCode::In
                                               : OpCode::InstanceOf;
      mChunk->emit(op, 0, 0, cur().line);
    }
  }

  void compileShift() {
    compileAdditive();
    while (at(TokKind::Shl) || at(TokKind::Shr) || at(TokKind::UShr)) {
      TokKind k = advance().kind;
      compileAdditive();
      OpCode op = (k == TokKind::Shl)   ? OpCode::Shl
                  : (k == TokKind::Shr) ? OpCode::Shr
                                        : OpCode::UShr;
      mChunk->emit(op, 0, 0, cur().line);
    }
  }

  void compileAdditive() {
    compileMultiplicative();
    while (at(TokKind::Plus) || at(TokKind::Minus)) {
      TokKind k = advance().kind;
      compileMultiplicative();
      mChunk->emit(k == TokKind::Plus ? OpCode::Add : OpCode::Sub, 0, 0, cur().line);
    }
  }

  void compileMultiplicative() {
    compileExponentiation();
    while (at(TokKind::Star) || at(TokKind::Slash) || at(TokKind::Percent)) {
      TokKind k = advance().kind;
      compileExponentiation();
      OpCode op = (k == TokKind::Star)    ? OpCode::Mul
                  : (k == TokKind::Slash) ? OpCode::Div
                                          : OpCode::Mod;
      mChunk->emit(op, 0, 0, cur().line);
    }
  }

  void compileExponentiation() {
    compileUnary();
    if (match(TokKind::StarStar)) {
      compileExponentiation();  // правоассоциативно
      mChunk->emit(OpCode::Pow, 0, 0, cur().line);
    }
  }

  void compileUnary() {
    uint32_t ln = cur().line;
    if (match(TokKind::Bang)) {
      compileUnary();
      mChunk->emit(OpCode::Not, 0, 0, ln);
      return;
    }
    if (match(TokKind::Tilde)) {
      compileUnary();
      mChunk->emit(OpCode::BitNot, 0, 0, ln);
      return;
    }
    if (match(TokKind::Minus)) {
      compileUnary();
      mChunk->emit(OpCode::Neg, 0, 0, ln);
      return;
    }
    if (match(TokKind::Plus)) {
      compileUnary();
      mChunk->emit(OpCode::Pos, 0, 0, ln);
      return;
    }
    if (match(TokKind::KwVoid)) {
      compileUnary();
      mChunk->emit(OpCode::Void, 0, 0, ln);
      return;
    }
    if (match(TokKind::KwAwait)) {
      compileUnary();
      mChunk->emit(OpCode::Await, 0, 0, ln);
      return;
    }
    if (match(TokKind::KwTypeof)) {
      if (at(TokKind::Ident) && peek().kind != TokKind::Dot &&
          peek().kind != TokKind::LBracket && peek().kind != TokKind::LParen) {
        std::string name = advance().text;
        mChunk->emit(OpCode::TypeOfVar, mChunk->addString(name), 0, ln);
      } else {
        compileUnary();
        mChunk->emit(OpCode::TypeOf, 0, 0, ln);
      }
      return;
    }
    if (match(TokKind::KwDelete)) {
      size_t start = mChunk->code.size();
      compileUnary();
      if (mChunk->code.size() > start &&
          mChunk->code.back().op == OpCode::GetProp) {
        int32_t k = mChunk->code.back().operand;
        mChunk->code.pop_back();
        mChunk->emit(OpCode::DeleteProp, k, 0, ln);
      } else if (mChunk->code.size() > start &&
                 mChunk->code.back().op == OpCode::GetElem) {
        mChunk->code.pop_back();
        mChunk->emit(OpCode::DeleteElem, 0, 0, ln);
      } else {
        mChunk->emit(OpCode::Pop, 0, 0, ln);
        mChunk->emit(OpCode::PushTrue, 0, 0, ln);
      }
      return;
    }
    if (at(TokKind::PlusPlus) || at(TokKind::MinusMinus)) {
      bool inc = (advance().kind == TokKind::PlusPlus);
      compileUpdate(inc, false, ln);
      return;
    }
    compilePostfix();
  }

  void compileUpdate(bool inc, bool isPostfix, uint32_t ln) {
    if (at(TokKind::Ident) && peek().kind != TokKind::Dot &&
        peek().kind != TokKind::LBracket) {
      std::string name = advance().text;
      int32_t idx = mChunk->addString(name);
      mChunk->emit(OpCode::GetVar, idx, 0, ln);
      if (isPostfix) mChunk->emit(OpCode::Dup, 0, 0, ln);
      mChunk->emit(OpCode::PushConst, mChunk->addConst(Value::Number(1)), 0, ln);
      mChunk->emit(inc ? OpCode::Add : OpCode::Sub, 0, 0, ln);
      mChunk->emit(OpCode::SetVar, idx, 0, ln);
      if (isPostfix) mChunk->emit(OpCode::Pop, 0, 0, ln);
      return;
    }
    size_t start = mChunk->code.size();
    compileCallOrMember();
    if (mChunk->code.size() > start &&
        mChunk->code.back().op == OpCode::GetProp) {
      int32_t keyIdx = mChunk->code.back().operand;
      mChunk->code.pop_back();
      std::string oTmp = "__uo_" + std::to_string(mTempCounter++);
      mChunk->emit(OpCode::DeclareVar, mChunk->addString(oTmp), 0, ln);
      mChunk->emit(OpCode::GetVar, mChunk->addString(oTmp), 0, ln);
      mChunk->emit(OpCode::GetProp, keyIdx, 0, ln);
      if (isPostfix) {
        std::string oldTmp = "__uv_" + std::to_string(mTempCounter++);
        mChunk->emit(OpCode::DeclareVar, mChunk->addString(oldTmp), 0, ln);
        mChunk->emit(OpCode::GetVar, mChunk->addString(oTmp), 0, ln);
        mChunk->emit(OpCode::GetVar, mChunk->addString(oldTmp), 0, ln);
        mChunk->emit(OpCode::PushConst, mChunk->addConst(Value::Number(1)), 0, ln);
        mChunk->emit(inc ? OpCode::Add : OpCode::Sub, 0, 0, ln);
        mChunk->emit(OpCode::SetProp, keyIdx, 0, ln);
        mChunk->emit(OpCode::Pop, 0, 0, ln);
        mChunk->emit(OpCode::GetVar, mChunk->addString(oldTmp), 0, ln);
      } else {
        std::string vTmp = "__uv_" + std::to_string(mTempCounter++);
        mChunk->emit(OpCode::PushConst, mChunk->addConst(Value::Number(1)), 0, ln);
        mChunk->emit(inc ? OpCode::Add : OpCode::Sub, 0, 0, ln);
        mChunk->emit(OpCode::DeclareVar, mChunk->addString(vTmp), 0, ln);
        mChunk->emit(OpCode::GetVar, mChunk->addString(oTmp), 0, ln);
        mChunk->emit(OpCode::GetVar, mChunk->addString(vTmp), 0, ln);
        mChunk->emit(OpCode::SetProp, keyIdx, 0, ln);
      }
      return;
    }
    throw ParseError("Invalid update target", ln);
  }

  void compilePostfix() {
    uint32_t ln = cur().line;
    if (at(TokKind::Ident) && !peek().precededByNewline &&
        (peek().kind == TokKind::PlusPlus || peek().kind == TokKind::MinusMinus)) {
      std::string name = advance().text;
      bool inc = (advance().kind == TokKind::PlusPlus);
      int32_t idx = mChunk->addString(name);
      mChunk->emit(OpCode::GetVar, idx, 0, ln);
      mChunk->emit(OpCode::Dup, 0, 0, ln);
      mChunk->emit(OpCode::PushConst, mChunk->addConst(Value::Number(1)), 0, ln);
      mChunk->emit(inc ? OpCode::Add : OpCode::Sub, 0, 0, ln);
      mChunk->emit(OpCode::SetVar, idx, 0, ln);
      mChunk->emit(OpCode::Pop, 0, 0, ln);
      return;
    }
    size_t start = mChunk->code.size();
    compileCallOrMember();
    if (!cur().precededByNewline &&
        (at(TokKind::PlusPlus) || at(TokKind::MinusMinus))) {
      bool inc = (advance().kind == TokKind::PlusPlus);
      if (mChunk->code.size() > start &&
          mChunk->code.back().op == OpCode::GetProp) {
        int32_t keyIdx = mChunk->code.back().operand;
        mChunk->code.pop_back();
        std::string oTmp = "__po_" + std::to_string(mTempCounter++);
        std::string oldTmp = "__pv_" + std::to_string(mTempCounter++);
        mChunk->emit(OpCode::DeclareVar, mChunk->addString(oTmp), 0, ln);
        mChunk->emit(OpCode::GetVar, mChunk->addString(oTmp), 0, ln);
        mChunk->emit(OpCode::GetProp, keyIdx, 0, ln);
        mChunk->emit(OpCode::DeclareVar, mChunk->addString(oldTmp), 0, ln);
        mChunk->emit(OpCode::GetVar, mChunk->addString(oTmp), 0, ln);
        mChunk->emit(OpCode::GetVar, mChunk->addString(oldTmp), 0, ln);
        mChunk->emit(OpCode::PushConst, mChunk->addConst(Value::Number(1)), 0, ln);
        mChunk->emit(inc ? OpCode::Add : OpCode::Sub, 0, 0, ln);
        mChunk->emit(OpCode::SetProp, keyIdx, 0, ln);
        mChunk->emit(OpCode::Pop, 0, 0, ln);
        mChunk->emit(OpCode::GetVar, mChunk->addString(oldTmp), 0, ln);
      }
    }
  }

  void compileCallArgs(int32_t& argc, bool& hasSpread) {
    argc = 0;
    hasSpread = false;
    // Сначала проверим, есть ли spread среди аргументов
    size_t scan = mPos;
    int depth = 0;
    while (scan < mToks.size()) {
      TokKind k = mToks[scan].kind;
      if (k == TokKind::LParen || k == TokKind::LBracket || k == TokKind::LBrace) ++depth;
      else if (k == TokKind::RParen || k == TokKind::RBracket || k == TokKind::RBrace) {
        if (depth == 0) break;
        --depth;
      } else if (depth == 0 && k == TokKind::Spread) {
        hasSpread = true;
        break;
      }
      ++scan;
    }

    if (!hasSpread) {
      while (!at(TokKind::RParen) && !at(TokKind::Eof)) {
        compileAssignment();
        ++argc;
        if (!match(TokKind::Comma)) break;
      }
      expect(TokKind::RParen);
      return;
    }

    // Собираем аргументы в массив для CallSpread / ConstructSpread
    mChunk->emit(OpCode::NewArray, 0, 0, cur().line);
    while (!at(TokKind::RParen) && !at(TokKind::Eof)) {
      if (match(TokKind::Spread)) {
        compileAssignment();
        mChunk->emit(OpCode::ArraySpread, 0, 0, cur().line);
      } else {
        compileAssignment();
        mChunk->emit(OpCode::ArrayPush, 0, 0, cur().line);
      }
      if (!match(TokKind::Comma)) break;
    }
    expect(TokKind::RParen);
  }

  void compileCallOrMember(bool inNew = false) {
    uint32_t ln = cur().line;
    if (match(TokKind::KwNew)) {
      compileCallOrMember(true);
      int32_t argc = 0;
      bool hasSpread = false;
      if (match(TokKind::LParen)) {
        compileCallArgs(argc, hasSpread);
      }
      if (hasSpread) {
        mChunk->emit(OpCode::ConstructSpread, 0, 0, ln);
      } else {
        mChunk->emit(OpCode::Construct, argc, 0, ln);
      }
    } else {
      compilePrimary();
    }

    while (true) {
      if (match(TokKind::Dot)) {
        std::string prop = expectPropertyName();
        mChunk->emit(OpCode::GetProp, mChunk->addString(prop), 0, cur().line);
      } else if (match(TokKind::OptChain)) {
        if (match(TokKind::LBracket)) {
          compileExpression();
          expect(TokKind::RBracket);
          mChunk->emit(OpCode::GetElemOpt, 0, 0, cur().line);
        } else if (match(TokKind::LParen)) {
          int32_t jNull = mChunk->emit(OpCode::JumpIfNullish, 0, 0, cur().line);
          int32_t argc = 0;
          bool hasSpread = false;
          compileCallArgs(argc, hasSpread);
          if (hasSpread) {
            mChunk->emit(OpCode::PushUndefined, 0, 0, cur().line);
            mChunk->emit(OpCode::Swap, 0, 0, cur().line);
            mChunk->emit(OpCode::CallSpread, 0, 0, cur().line);
          } else {
            mChunk->emit(OpCode::Call, argc, 0, cur().line);
          }
          mChunk->patchJump(jNull, static_cast<int32_t>(mChunk->code.size()));
        } else {
          std::string prop = expectPropertyName();
          mChunk->emit(OpCode::GetPropOpt, mChunk->addString(prop), 0, cur().line);
        }
      } else if (match(TokKind::LBracket)) {
        compileExpression();
        expect(TokKind::RBracket);
        mChunk->emit(OpCode::GetElem, 0, 0, cur().line);
      } else if (!inNew && match(TokKind::LParen)) {
        // Вызов метода сохраняет правильный thisVal!
        bool isMethod = false;
        if (!mChunk->code.empty() &&
            (mChunk->code.back().op == OpCode::GetProp ||
             mChunk->code.back().op == OpCode::GetPropOpt)) {
          auto instr = mChunk->code.back();
          mChunk->code.pop_back();
          mChunk->emit(OpCode::Dup, 0, 0, cur().line);
          mChunk->emit(instr.op, instr.operand, instr.flags, instr.line);
          isMethod = true;
        } else if (!mChunk->code.empty() &&
                   (mChunk->code.back().op == OpCode::GetElem ||
                    mChunk->code.back().op == OpCode::GetElemOpt)) {
          auto instr = mChunk->code.back();
          mChunk->code.pop_back();
          std::string kTmp = "__mk_" + std::to_string(mTempCounter++);
          mChunk->emit(OpCode::DeclareVar, mChunk->addString(kTmp), 0, cur().line);
          mChunk->emit(OpCode::Dup, 0, 0, cur().line);
          mChunk->emit(OpCode::GetVar, mChunk->addString(kTmp), 0, cur().line);
          mChunk->emit(instr.op, instr.operand, instr.flags, instr.line);
          isMethod = true;
        }

        int32_t argc = 0;
        bool hasSpread = false;
        compileCallArgs(argc, hasSpread);
        if (hasSpread) {
          if (!isMethod) {
            // Стек: fn, argsArray -> вставим undefined thisVal перед fn через temp
            std::string aTmp = "__sa_" + std::to_string(mTempCounter++);
            std::string fTmp = "__sf_" + std::to_string(mTempCounter++);
            mChunk->emit(OpCode::DeclareVar, mChunk->addString(aTmp), 0, cur().line);
            mChunk->emit(OpCode::DeclareVar, mChunk->addString(fTmp), 0, cur().line);
            mChunk->emit(OpCode::PushUndefined, 0, 0, cur().line);
            mChunk->emit(OpCode::GetVar, mChunk->addString(fTmp), 0, cur().line);
            mChunk->emit(OpCode::GetVar, mChunk->addString(aTmp), 0, cur().line);
          }
          mChunk->emit(OpCode::CallSpread, 0, 0, cur().line);
        } else {
          mChunk->emit(isMethod ? OpCode::CallMethod : OpCode::Call, argc, 0,
                       cur().line);
        }
      } else {
        break;
      }
    }
  }

  void compileTemplateLiteral(const std::string& raw, uint32_t ln) {
    std::string literal;
    bool started = false;
    auto pushPart = [&](const std::string& s) {
      mChunk->emit(OpCode::PushConst, mChunk->addString(s), 0, ln);
      if (started) mChunk->emit(OpCode::Add, 0, 0, ln);
      started = true;
    };

    size_t i = 0;
    const size_t n = raw.size();
    while (i < n) {
      if (raw[i] == '\\' && i + 1 < n) {
        char e = raw[i + 1];
        i += 2;
        if (e == 'n') literal.push_back('\n');
        else if (e == 'r') literal.push_back('\r');
        else if (e == 't') literal.push_back('\t');
        else literal.push_back(e);
        continue;
      }
      if (raw[i] == '$' && i + 1 < n && raw[i + 1] == '{') {
        if (!literal.empty() || !started) {
          pushPart(literal);
          literal.clear();
        }
        i += 2;
        size_t exprStart = i;
        int depth = 1;
        while (i < n && depth > 0) {
          if (raw[i] == '{') ++depth;
          else if (raw[i] == '}') --depth;
          if (depth > 0) ++i;
        }
        std::string exprSrc = raw.substr(exprStart, i - exprStart);
        if (i < n) ++i;  // '}'
        auto subToks = TokenizeJs(exprSrc);
        size_t subPos = 0;
        Compiler sub(subToks, subPos, mChunk);
        sub.compileExpressionPublic();
        if (started) mChunk->emit(OpCode::Add, 0, 0, ln);
        started = true;
        continue;
      }
      literal.push_back(raw[i++]);
    }
    if (!literal.empty() || !started) {
      pushPart(literal);
    }
  }

  void compilePrimary() {
    uint32_t ln = cur().line;
    if (at(TokKind::Number)) {
      double v = advance().numVal;
      mChunk->emit(OpCode::PushConst, mChunk->addConst(Value::Number(v)), 0, ln);
      return;
    }
    if (at(TokKind::BigInt)) {
      std::string raw = advance().text;
      auto parsed = BigInt::parse(raw, true);
      if (!parsed.has_value()) {
        throw ParseError("Invalid BigInt literal: " + raw + "n", ln);
      }
      mChunk->emit(OpCode::PushConst,
                   mChunk->addConst(Value::BigIntVal(std::move(*parsed))), 0, ln);
      return;
    }
    if (at(TokKind::String)) {
      std::string s = advance().text;
      mChunk->emit(OpCode::PushConst, mChunk->addString(s), 0, ln);
      return;
    }
    if (at(TokKind::Template)) {
      std::string raw = advance().text;
      compileTemplateLiteral(raw, ln);
      return;
    }
    if (at(TokKind::RegExp)) {
      std::string data = advance().text;
      mChunk->emit(OpCode::NewRegExp, mChunk->addString(data), 0, ln);
      return;
    }
    if (match(TokKind::KwTrue)) {
      mChunk->emit(OpCode::PushTrue, 0, 0, ln);
      return;
    }
    if (match(TokKind::KwFalse)) {
      mChunk->emit(OpCode::PushFalse, 0, 0, ln);
      return;
    }
    if (match(TokKind::KwNull)) {
      mChunk->emit(OpCode::PushNull, 0, 0, ln);
      return;
    }
    if (match(TokKind::KwThis)) {
      mChunk->emit(OpCode::PushThis, 0, 0, ln);
      return;
    }
    if (match(TokKind::KwSuper)) {
      // super в методе/конструкторе: ищем родительский конструктор __super__
      mChunk->emit(OpCode::GetVar, mChunk->addString("__super__"), 0, ln);
      return;
    }
    if (at(TokKind::Ident)) {
      std::string name = advance().text;
      mChunk->emit(OpCode::GetVar, mChunk->addString(name), 0, ln);
      return;
    }
    if (match(TokKind::LParen)) {
      compileExpression();
      expect(TokKind::RParen);
      return;
    }
    if (match(TokKind::LBracket)) {
      mChunk->emit(OpCode::NewArray, 0, 0, ln);
      while (!at(TokKind::RBracket) && !at(TokKind::Eof)) {
        if (match(TokKind::Comma)) {
          mChunk->emit(OpCode::PushUndefined, 0, 0, cur().line);
          mChunk->emit(OpCode::ArrayPush, 0, 0, cur().line);
          continue;
        }
        if (match(TokKind::Spread)) {
          compileAssignment();
          mChunk->emit(OpCode::ArraySpread, 0, 0, cur().line);
        } else {
          compileAssignment();
          mChunk->emit(OpCode::ArrayPush, 0, 0, cur().line);
        }
        if (!match(TokKind::Comma)) break;
      }
      expect(TokKind::RBracket);
      return;
    }
    if (match(TokKind::LBrace)) {
      mChunk->emit(OpCode::NewObject, 0, 0, ln);
      while (!at(TokKind::RBrace) && !at(TokKind::Eof)) {
        if (match(TokKind::Spread)) {
          compileAssignment();
          mChunk->emit(OpCode::ObjectSpread, 0, 0, cur().line);
        } else if (match(TokKind::Star)) {
          // Генератор-метод в литерале объекта: *gen() {} или *[Symbol.iterator]() {}
          if (match(TokKind::LBracket)) {
            mChunk->emit(OpCode::Dup, 0, 0, cur().line);
            compileAssignment();
            expect(TokKind::RBracket);
            int32_t fnIdx = compileFunctionProto("", false, false, true);
            mChunk->emit(OpCode::CreateClosure, fnIdx, 0, cur().line);
            mChunk->emit(OpCode::SetElem, 0, 0, cur().line);
            mChunk->emit(OpCode::Pop, 0, 0, cur().line);
          } else {
            std::string key = expectPropertyName();
            int32_t fnIdx = compileFunctionProto(key, false, false, true);
            mChunk->emit(OpCode::CreateClosure, fnIdx, 0, cur().line);
            mChunk->emit(OpCode::DefineMethod, mChunk->addString(key), 0, cur().line);
          }
        } else if (match(TokKind::LBracket)) {
          // Вычисляемый ключ {[expr]: val}
          mChunk->emit(OpCode::Dup, 0, 0, cur().line);
          compileAssignment();
          expect(TokKind::RBracket);
          if (at(TokKind::LParen)) {
            int32_t fnIdx = compileFunctionProto("", false, false);
            mChunk->emit(OpCode::CreateClosure, fnIdx, 0, cur().line);
          } else {
            expect(TokKind::Colon);
            compileAssignment();
          }
          mChunk->emit(OpCode::SetElem, 0, 0, cur().line);
          mChunk->emit(OpCode::Pop, 0, 0, cur().line);
        } else if (at(TokKind::Ident) &&
                   (cur().text == "get" || cur().text == "set") &&
                   peek().kind != TokKind::Colon &&
                   peek().kind != TokKind::Comma &&
                   peek().kind != TokKind::RBrace &&
                   peek().kind != TokKind::LParen) {
          bool isGet = (advance().text == "get");
          std::string key = expectPropertyName();
          int32_t fnIdx = compileFunctionProto(key, false, false);
          mChunk->emit(OpCode::CreateClosure, fnIdx, 0, cur().line);
          mChunk->emit(isGet ? OpCode::DefineGetter : OpCode::DefineSetter,
                       mChunk->addString(key), 0, cur().line);
        } else {
          std::string key = expectPropertyName();
          if (at(TokKind::LParen)) {
            int32_t fnIdx = compileFunctionProto(key, false, false);
            mChunk->emit(OpCode::CreateClosure, fnIdx, 0, cur().line);
            mChunk->emit(OpCode::DefineMethod, mChunk->addString(key), 0, cur().line);
          } else if (match(TokKind::Colon)) {
            mChunk->emit(OpCode::Dup, 0, 0, cur().line);
            compileAssignment();
            mChunk->emit(OpCode::SetProp, mChunk->addString(key), 0, cur().line);
            mChunk->emit(OpCode::Pop, 0, 0, cur().line);
          } else {
            // Shorthand { key }
            mChunk->emit(OpCode::Dup, 0, 0, cur().line);
            mChunk->emit(OpCode::GetVar, mChunk->addString(key), 0, cur().line);
            mChunk->emit(OpCode::SetProp, mChunk->addString(key), 0, cur().line);
            mChunk->emit(OpCode::Pop, 0, 0, cur().line);
          }
        }
        if (!match(TokKind::Comma)) break;
      }
      expect(TokKind::RBrace);
      return;
    }
    if (at(TokKind::KwFunction) ||
        (at(TokKind::KwAsync) && peek().kind == TokKind::KwFunction)) {
      bool isAsync = match(TokKind::KwAsync);
      advance();  // function
      bool isGenerator = match(TokKind::Star);
      std::string name;
      if (at(TokKind::Ident)) name = advance().text;
      int32_t fnIdx = compileFunctionProto(name, false, isAsync, isGenerator);
      mChunk->emit(OpCode::CreateClosure, fnIdx, 0, ln);
      return;
    }
    if (at(TokKind::KwClass)) {
      compileClass(false);
      return;
    }

    throw ParseError("Unexpected token in expression: '" + cur().text + "'", ln);
  }

  const std::vector<Token>& mToks;
  size_t& mPos;
  std::shared_ptr<BytecodeChunk> mChunk;
  std::vector<LoopCtx> mLoops;
  uint32_t mTempCounter{0};
};

}  // namespace

CompileResult CompileScript(std::string_view source) {
  CompileResult res;
  try {
    auto tokens = TokenizeJs(source);
    auto chunk = std::make_shared<BytecodeChunk>();
    size_t pos = 0;
    Compiler compiler(tokens, pos, chunk);
    compiler.compileProgram();
    res.ok = true;
    res.chunk = std::move(chunk);
  } catch (const ParseError& e) {
    res.ok = false;
    res.errorMessage = e.what();
    res.errorLine = e.line;
  } catch (const std::exception& e) {
    res.ok = false;
    res.errorMessage = e.what();
  }
  return res;
}

std::string Disassemble(const BytecodeChunk& chunk) {
  std::ostringstream oss;
  for (size_t i = 0; i < chunk.code.size(); ++i) {
    const auto& ins = chunk.code[i];
    oss << i << ": op=" << static_cast<int>(ins.op)
        << " arg=" << ins.operand << " line=" << ins.line << "\n";
  }
  return oss.str();
}

}  // namespace js
