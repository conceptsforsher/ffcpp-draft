/* MPL 2.0 - style/cssparser
 *
 * Реализация токенизатора CSS Syntax Level 3 и парсера An+B
 * (перевод third_party/rust/cssparser/src/tokenizer.rs и nth.rs).
 */
#include "style/cssparser/tokenizer.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>

namespace style::cssparser {

namespace {

bool IsWhitespaceChar(char c) noexcept {
  return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f';
}

bool IsDigit(char c) noexcept { return c >= '0' && c <= '9'; }

bool IsHexDigit(char c) noexcept {
  return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') ||
         (c >= 'A' && c <= 'F');
}

uint32_t HexVal(char c) noexcept {
  if (c >= '0' && c <= '9') return static_cast<uint32_t>(c - '0');
  if (c >= 'a' && c <= 'f') return static_cast<uint32_t>(c - 'a' + 10);
  if (c >= 'A' && c <= 'F') return static_cast<uint32_t>(c - 'A' + 10);
  return 0;
}

bool IsNameStartChar(unsigned char c) noexcept {
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' ||
         c >= 0x80;
}

bool IsNameChar(unsigned char c) noexcept {
  return IsNameStartChar(c) || (c >= '0' && c <= '9') || c == '-';
}

bool EqualsIgnoreCaseAscii(std::string_view a, std::string_view b) noexcept {
  if (a.size() != b.size()) return false;
  for (size_t i = 0; i < a.size(); ++i) {
    if (std::tolower(static_cast<unsigned char>(a[i])) !=
        std::tolower(static_cast<unsigned char>(b[i]))) {
      return false;
    }
  }
  return true;
}

}  // namespace

Tokenizer::Tokenizer(std::string_view input) noexcept : mInput(input) {}

char Tokenizer::PeekChar(size_t lookahead) const noexcept {
  if (mPos + lookahead >= mInput.size()) return '\0';
  return mInput[mPos + lookahead];
}

void Tokenizer::AppendUtf8(uint32_t cp, std::string& out) {
  if (cp == 0 || cp > 0x10FFFFU || (cp >= 0xD800U && cp <= 0xDFFFU)) {
    cp = 0xFFFDU;  // CSS Syntax L3 §4.3.7: замена на U+FFFD
  }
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

bool Tokenizer::IsValidEscape(size_t pos) const noexcept {
  if (pos + 1 >= mInput.size() || mInput[pos] != '\\') return false;
  char next = mInput[pos + 1];
  return next != '\n' && next != '\r' && next != '\f';
}

bool Tokenizer::StartsWithIdentifier(size_t pos) const noexcept {
  if (pos >= mInput.size()) return false;
  unsigned char c0 = static_cast<unsigned char>(mInput[pos]);
  if (c0 == '-') {
    if (pos + 1 >= mInput.size()) return false;
    unsigned char c1 = static_cast<unsigned char>(mInput[pos + 1]);
    return IsNameStartChar(c1) || c1 == '-' || IsValidEscape(pos + 1);
  }
  if (IsNameStartChar(c0)) return true;
  if (c0 == '\\') return IsValidEscape(pos);
  return false;
}

bool Tokenizer::StartsWithNumber(size_t pos) const noexcept {
  if (pos >= mInput.size()) return false;
  char c0 = mInput[pos];
  if (c0 == '+' || c0 == '-') {
    if (pos + 1 >= mInput.size()) return false;
    char c1 = mInput[pos + 1];
    if (IsDigit(c1)) return true;
    return c1 == '.' && pos + 2 < mInput.size() && IsDigit(mInput[pos + 2]);
  }
  if (c0 == '.') {
    return pos + 1 < mInput.size() && IsDigit(mInput[pos + 1]);
  }
  return IsDigit(c0);
}

uint32_t Tokenizer::ConsumeEscape() {
  // Предполагается, что '\\' уже пропущен.
  if (mPos >= mInput.size()) return 0xFFFDU;
  char c = mInput[mPos++];
  if (IsHexDigit(c)) {
    uint32_t cp = HexVal(c);
    int digits = 1;
    while (digits < 6 && mPos < mInput.size() && IsHexDigit(mInput[mPos])) {
      cp = (cp << 4) | HexVal(mInput[mPos++]);
      ++digits;
    }
    // CSS Syntax L3 §4.3.7: пропускаем один замыкающий пробельный символ.
    if (mPos < mInput.size()) {
      if (mInput[mPos] == '\r' && mPos + 1 < mInput.size() &&
          mInput[mPos + 1] == '\n') {
        mPos += 2;
      } else if (IsWhitespaceChar(mInput[mPos])) {
        ++mPos;
      }
    }
    return cp;
  }
  return static_cast<unsigned char>(c);
}

std::string Tokenizer::ConsumeName() {
  std::string out;
  while (mPos < mInput.size()) {
    unsigned char c = static_cast<unsigned char>(mInput[mPos]);
    if (IsNameChar(c)) {
      out.push_back(static_cast<char>(c));
      ++mPos;
    } else if (IsValidEscape(mPos)) {
      ++mPos;  // пропускаем '\\'
      AppendUtf8(ConsumeEscape(), out);
    } else {
      break;
    }
  }
  return out;
}

Token Tokenizer::ConsumeNumeric() {
  Token tok;
  tok.startOffset = mPos;
  size_t numStart = mPos;
  bool isInt = true;

  if (mPos < mInput.size() && (mInput[mPos] == '+' || mInput[mPos] == '-')) {
    ++mPos;
  }
  while (mPos < mInput.size() && IsDigit(mInput[mPos])) {
    ++mPos;
  }
  if (mPos + 1 < mInput.size() && mInput[mPos] == '.' &&
      IsDigit(mInput[mPos + 1])) {
    isInt = false;
    mPos += 2;
    while (mPos < mInput.size() && IsDigit(mInput[mPos])) {
      ++mPos;
    }
  }
  if (mPos < mInput.size() && (mInput[mPos] == 'e' || mInput[mPos] == 'E')) {
    size_t expPos = mPos + 1;
    if (expPos < mInput.size() &&
        (mInput[expPos] == '+' || mInput[expPos] == '-')) {
      ++expPos;
    }
    if (expPos < mInput.size() && IsDigit(mInput[expPos])) {
      isInt = false;
      mPos = expPos + 1;
      while (mPos < mInput.size() && IsDigit(mInput[mPos])) {
        ++mPos;
      }
    }
  }

  std::string numStr(mInput.substr(numStart, mPos - numStart));
  tok.text = numStr;
  tok.isInteger = isInt;
  tok.numericValue = std::strtod(numStr.c_str(), nullptr);
  if (isInt) {
    tok.intValue = std::strtoll(numStr.c_str(), nullptr, 10);
  }

  if (StartsWithIdentifier(mPos)) {
    tok.type = TokenType::Dimension;
    tok.unit = ConsumeName();
  } else if (mPos < mInput.size() && mInput[mPos] == '%') {
    ++mPos;
    tok.type = TokenType::Percentage;
  } else {
    tok.type = TokenType::Number;
  }
  tok.endOffset = mPos;
  return tok;
}

Token Tokenizer::ConsumeString(char quote) {
  Token tok;
  tok.type = TokenType::QuotedString;
  tok.startOffset = mPos - 1;  // quote уже прочитан
  while (mPos < mInput.size()) {
    char c = mInput[mPos++];
    if (c == quote) {
      tok.endOffset = mPos;
      return tok;
    }
    if (c == '\n' || c == '\r' || c == '\f') {
      --mPos;
      tok.type = TokenType::BadString;
      tok.endOffset = mPos;
      return tok;
    }
    if (c == '\\') {
      if (mPos >= mInput.size()) {
        break;  // EOF внутри строки допустим по CSS Syntax L3
      }
      if (mInput[mPos] == '\n' || mInput[mPos] == '\f') {
        ++mPos;
      } else if (mInput[mPos] == '\r') {
        ++mPos;
        if (mPos < mInput.size() && mInput[mPos] == '\n') ++mPos;
      } else {
        AppendUtf8(ConsumeEscape(), tok.text);
      }
    } else {
      tok.text.push_back(c);
    }
  }
  tok.endOffset = mPos;
  return tok;
}

void Tokenizer::ConsumeBadUrlRemnants() {
  while (mPos < mInput.size()) {
    char c = mInput[mPos++];
    if (c == ')') return;
    if (c == '\\' && mPos < mInput.size() && mInput[mPos] != '\n') {
      (void)ConsumeEscape();
    }
  }
}

Token Tokenizer::ConsumeUrl(size_t startPos) {
  Token tok;
  tok.type = TokenType::UnquotedUrl;
  tok.startOffset = startPos;

  while (mPos < mInput.size() && IsWhitespaceChar(mInput[mPos])) {
    ++mPos;
  }
  while (mPos < mInput.size()) {
    char c = mInput[mPos++];
    if (c == ')') {
      tok.endOffset = mPos;
      return tok;
    }
    if (IsWhitespaceChar(c)) {
      while (mPos < mInput.size() && IsWhitespaceChar(mInput[mPos])) ++mPos;
      if (mPos >= mInput.size() || mInput[mPos] == ')') {
        if (mPos < mInput.size()) ++mPos;
        tok.endOffset = mPos;
        return tok;
      }
      ConsumeBadUrlRemnants();
      tok.type = TokenType::BadUrl;
      tok.text.clear();
      tok.endOffset = mPos;
      return tok;
    }
    if (c == '"' || c == '\'' || c == '(' ||
        static_cast<unsigned char>(c) <= 0x08 || c == 0x0B ||
        (static_cast<unsigned char>(c) >= 0x0E &&
         static_cast<unsigned char>(c) <= 0x1F) ||
        c == 0x7F) {
      ConsumeBadUrlRemnants();
      tok.type = TokenType::BadUrl;
      tok.text.clear();
      tok.endOffset = mPos;
      return tok;
    }
    if (c == '\\') {
      if (mPos < mInput.size() && mInput[mPos] != '\n' &&
          mInput[mPos] != '\r' && mInput[mPos] != '\f') {
        AppendUtf8(ConsumeEscape(), tok.text);
      } else {
        ConsumeBadUrlRemnants();
        tok.type = TokenType::BadUrl;
        tok.text.clear();
        tok.endOffset = mPos;
        return tok;
      }
    } else {
      tok.text.push_back(c);
    }
  }
  tok.endOffset = mPos;
  return tok;
}

Token Tokenizer::Next() {
  // Пропуск комментариев /* ... */ (CSS Syntax L3 §4.3.2).
  while (mPos + 1 < mInput.size() && mInput[mPos] == '/' &&
         mInput[mPos + 1] == '*') {
    mPos += 2;
    size_t close = mInput.find("*/", mPos);
    if (close == std::string_view::npos) {
      mPos = mInput.size();
      break;
    }
    mPos = close + 2;
  }

  Token tok;
  tok.startOffset = mPos;
  if (mPos >= mInput.size()) {
    tok.type = TokenType::EndOfFile;
    tok.endOffset = mPos;
    return tok;
  }

  char c = mInput[mPos];

  if (IsWhitespaceChar(c)) {
    while (mPos < mInput.size() && IsWhitespaceChar(mInput[mPos])) ++mPos;
    tok.type = TokenType::Whitespace;
    tok.text = " ";
    tok.endOffset = mPos;
    return tok;
  }

  if (c == '"' || c == '\'') {
    ++mPos;
    return ConsumeString(c);
  }

  if (c == '#') {
    ++mPos;
    if (mPos < mInput.size() &&
        (IsNameChar(static_cast<unsigned char>(mInput[mPos])) ||
         IsValidEscape(mPos))) {
      bool isId = StartsWithIdentifier(mPos);
      tok.type = isId ? TokenType::IdHash : TokenType::Hash;
      tok.text = ConsumeName();
    } else {
      tok.type = TokenType::Delim;
      tok.delim = '#';
    }
    tok.endOffset = mPos;
    return tok;
  }

  if (c == '(') { ++mPos; tok.type = TokenType::OpenParen; tok.endOffset = mPos; return tok; }
  if (c == ')') { ++mPos; tok.type = TokenType::CloseParen; tok.endOffset = mPos; return tok; }
  if (c == '[') { ++mPos; tok.type = TokenType::OpenSquare; tok.endOffset = mPos; return tok; }
  if (c == ']') { ++mPos; tok.type = TokenType::CloseSquare; tok.endOffset = mPos; return tok; }
  if (c == '{') { ++mPos; tok.type = TokenType::OpenCurly; tok.endOffset = mPos; return tok; }
  if (c == '}') { ++mPos; tok.type = TokenType::CloseCurly; tok.endOffset = mPos; return tok; }
  if (c == ',') { ++mPos; tok.type = TokenType::Comma; tok.endOffset = mPos; return tok; }
  if (c == ':') { ++mPos; tok.type = TokenType::Colon; tok.endOffset = mPos; return tok; }
  if (c == ';') { ++mPos; tok.type = TokenType::Semicolon; tok.endOffset = mPos; return tok; }

  // Атрибутные операторы ~=, |=, ^=, $=, *=.
  if (PeekChar(1) == '=') {
    if (c == '~') { mPos += 2; tok.type = TokenType::IncludeMatch; tok.endOffset = mPos; return tok; }
    if (c == '|') { mPos += 2; tok.type = TokenType::DashMatch; tok.endOffset = mPos; return tok; }
    if (c == '^') { mPos += 2; tok.type = TokenType::PrefixMatch; tok.endOffset = mPos; return tok; }
    if (c == '$') { mPos += 2; tok.type = TokenType::SuffixMatch; tok.endOffset = mPos; return tok; }
    if (c == '*') { mPos += 2; tok.type = TokenType::SubstringMatch; tok.endOffset = mPos; return tok; }
  }

  // CDO <!--
  if (c == '<' && mPos + 3 < mInput.size() &&
      mInput.substr(mPos, 4) == "<!--") {
    mPos += 4;
    tok.type = TokenType::CDO;
    tok.endOffset = mPos;
    return tok;
  }

  // Число (+, -, ., цифра).
  if (StartsWithNumber(mPos)) {
    return ConsumeNumeric();
  }

  // CDC -->
  if (c == '-' && mPos + 2 < mInput.size() &&
      mInput.substr(mPos, 3) == "-->") {
    mPos += 3;
    tok.type = TokenType::CDC;
    tok.endOffset = mPos;
    return tok;
  }

  if (c == '@') {
    ++mPos;
    if (StartsWithIdentifier(mPos)) {
      tok.type = TokenType::AtKeyword;
      tok.text = ConsumeName();
    } else {
      tok.type = TokenType::Delim;
      tok.delim = '@';
    }
    tok.endOffset = mPos;
    return tok;
  }

  // Идентификатор / функция / url(...).
  if (StartsWithIdentifier(mPos)) {
    size_t startPos = mPos;
    std::string name = ConsumeName();
    if (mPos < mInput.size() && mInput[mPos] == '(') {
      ++mPos;
      if (EqualsIgnoreCaseAscii(name, "url")) {
        size_t save = mPos;
        while (save < mInput.size() && IsWhitespaceChar(mInput[save])) ++save;
        if (save < mInput.size() &&
            (mInput[save] == '"' || mInput[save] == '\'')) {
          tok.type = TokenType::Function;
          tok.text = std::move(name);
          tok.endOffset = mPos;
          return tok;
        }
        return ConsumeUrl(startPos);
      }
      tok.type = TokenType::Function;
      tok.text = std::move(name);
      tok.endOffset = mPos;
      return tok;
    }
    tok.type = TokenType::Ident;
    tok.text = std::move(name);
    tok.endOffset = mPos;
    return tok;
  }

  // Прочий одиночный символ -> Delim.
  ++mPos;
  tok.type = TokenType::Delim;
  tok.delim = c;
  tok.text.assign(1, c);
  tok.endOffset = mPos;
  return tok;
}

Token Tokenizer::Peek() {
  size_t saved = mPos;
  Token t = Next();
  mPos = saved;
  return t;
}

std::vector<Token> Tokenizer::TokenizeAll() {
  std::vector<Token> out;
  while (true) {
    Token t = Next();
    bool eof = (t.type == TokenType::EndOfFile);
    out.push_back(std::move(t));
    if (eof) break;
  }
  return out;
}

//-----------------------------------------------------------------------------
// Разбор An+B (CSS Syntax Level 3 §6 / cssparser/src/nth.rs)
//-----------------------------------------------------------------------------

std::optional<AnPlusB> ParseAnPlusB(std::string_view input) {
  // Сжимаем пробелы и приводим к нижнему регистру (сохраняя знаки).
  std::string s;
  for (char c : input) {
    if (!IsWhitespaceChar(c)) {
      s.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
    }
  }
  if (s.empty()) return std::nullopt;
  if (s == "odd") return AnPlusB{2, 1};
  if (s == "even") return AnPlusB{2, 0};

  size_t nPos = s.find('n');
  if (nPos == std::string::npos) {
    // Чистое целое B.
    char* endp = nullptr;
    long val = std::strtol(s.c_str(), &endp, 10);
    if (!endp || *endp != '\0') return std::nullopt;
    return AnPlusB{0, static_cast<int32_t>(val)};
  }

  // Разбор коэффициента A перед 'n'.
  int32_t a = 1;
  std::string aPart = s.substr(0, nPos);
  if (aPart.empty() || aPart == "+") {
    a = 1;
  } else if (aPart == "-") {
    a = -1;
  } else {
    char* endp = nullptr;
    long val = std::strtol(aPart.c_str(), &endp, 10);
    if (!endp || *endp != '\0') return std::nullopt;
    a = static_cast<int32_t>(val);
  }

  // Разбор сдвига B после 'n'.
  int32_t b = 0;
  std::string bPart = s.substr(nPos + 1);
  if (!bPart.empty()) {
    if (bPart[0] != '+' && bPart[0] != '-') return std::nullopt;
    if (bPart.size() < 2) return std::nullopt;
    char* endp = nullptr;
    long val = std::strtol(bPart.c_str(), &endp, 10);
    if (!endp || *endp != '\0') return std::nullopt;
    b = static_cast<int32_t>(val);
  }

  return AnPlusB{a, b};
}

std::vector<std::string> SplitTopLevel(std::string_view input, char delimiter) {
  std::vector<std::string> parts;
  int paren = 0, bracket = 0, brace = 0;
  char inQuote = 0;
  size_t start = 0;

  for (size_t i = 0; i < input.size(); ++i) {
    char c = input[i];
    if (inQuote != 0) {
      if (c == '\\' && i + 1 < input.size()) {
        ++i;
      } else if (c == inQuote) {
        inQuote = 0;
      }
      continue;
    }
    if (c == '"' || c == '\'') {
      inQuote = c;
    } else if (c == '(') {
      ++paren;
    } else if (c == ')' && paren > 0) {
      --paren;
    } else if (c == '[') {
      ++bracket;
    } else if (c == ']' && bracket > 0) {
      --bracket;
    } else if (c == '{') {
      ++brace;
    } else if (c == '}' && brace > 0) {
      --brace;
    } else if (c == delimiter && paren == 0 && bracket == 0 && brace == 0) {
      parts.emplace_back(input.substr(start, i - start));
      start = i + 1;
    }
  }
  parts.emplace_back(input.substr(start));
  return parts;
}

std::string StripComments(std::string_view input) {
  std::string out;
  out.reserve(input.size());
  char inQuote = 0;
  for (size_t i = 0; i < input.size(); ++i) {
    char c = input[i];
    if (inQuote != 0) {
      out.push_back(c);
      if (c == '\\' && i + 1 < input.size()) {
        out.push_back(input[++i]);
      } else if (c == inQuote) {
        inQuote = 0;
      }
      continue;
    }
    if (c == '"' || c == '\'') {
      inQuote = c;
      out.push_back(c);
    } else if (c == '/' && i + 1 < input.size() && input[i + 1] == '*') {
      i += 2;
      while (i + 1 < input.size() && !(input[i] == '*' && input[i + 1] == '/')) {
        ++i;
      }
      if (i + 1 < input.size()) ++i;  // пропускаем '/'
    } else {
      out.push_back(c);
    }
  }
  return out;
}

}  // namespace style::cssparser
