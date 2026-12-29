/* MPL 2.0 - style/cssparser
 *
 * Перевод на C++20 токенизатора CSS Syntax Level 3 и парсера An+B
 * из Rust-крейта Mozilla cssparser:
 *   - third_party/rust/cssparser/src/tokenizer.rs
 *   - third_party/rust/cssparser/src/parser.rs
 *   - third_party/rust/cssparser/src/nth.rs
 */
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace style::cssparser {

enum class TokenType : uint8_t {
  Ident = 0,
  Function,
  AtKeyword,
  Hash,
  IdHash,
  QuotedString,
  UnquotedUrl,
  Number,
  Percentage,
  Dimension,
  Whitespace,
  Colon,
  Semicolon,
  Comma,
  IncludeMatch,     // ~=
  DashMatch,        // |=
  PrefixMatch,      // ^=
  SuffixMatch,      // $=
  SubstringMatch,   // *=
  CDO,              // <!--
  CDC,              // -->
  OpenParen,        // (
  CloseParen,       // )
  OpenSquare,       // [
  CloseSquare,      // ]
  OpenCurly,        // {
  CloseCurly,       // }
  Delim,
  BadString,
  BadUrl,
  EndOfFile,
};

struct Token {
  TokenType type{TokenType::EndOfFile};
  std::string text;       // Декодированный текст (идентификатор, строка, URL, имя функции)
  std::string unit;       // Единица измерения для Dimension
  double numericValue{0.0};
  int64_t intValue{0};
  bool isInteger{false};
  char delim{0};
  size_t startOffset{0};
  size_t endOffset{0};
};

// Пара коэффициентов An+B для :nth-child / :nth-of-type (CSS Syntax L3 §6).
struct AnPlusB {
  int32_t a{0};
  int32_t b{0};

  // Проверяет, соответствует ли 1-индексированная позиция index (>= 1) формуле An+B.
  bool Matches(int32_t index) const noexcept {
    if (index < 1) return false;
    if (a == 0) return index == b;
    int32_t diff = index - b;
    if (a > 0) {
      return diff >= 0 && (diff % a) == 0;
    }
    return diff <= 0 && (diff % a) == 0;
  }
};

// Потоковый токенизатор CSS Syntax Level 3.
class Tokenizer {
 public:
  explicit Tokenizer(std::string_view input) noexcept;

  // Возвращает следующий токен (EndOfFile по достижении конца).
  Token Next();

  // Предпросмотр следующего токена без продвижения позиции.
  Token Peek();

  // Полная токенизация оставшегося входа (до EndOfFile).
  std::vector<Token> TokenizeAll();

  size_t Position() const noexcept { return mPos; }
  bool IsEof() const noexcept { return mPos >= mInput.size(); }
  std::string_view Remaining() const noexcept { return mInput.substr(mPos); }

 private:
  char PeekChar(size_t lookahead = 0) const noexcept;
  bool StartsWithIdentifier(size_t pos) const noexcept;
  bool StartsWithNumber(size_t pos) const noexcept;
  bool IsValidEscape(size_t pos) const noexcept;
  uint32_t ConsumeEscape();
  std::string ConsumeName();
  Token ConsumeNumeric();
  Token ConsumeString(char quote);
  Token ConsumeUrl(size_t startPos);
  void ConsumeBadUrlRemnants();
  static void AppendUtf8(uint32_t cp, std::string& out);

  std::string_view mInput;
  size_t mPos{0};
};

// Парсер микросинтаксиса An+B ("odd", "even", "2n+1", "-n+3", "4n - 1", "5").
std::optional<AnPlusB> ParseAnPlusB(std::string_view input);

// Разбор сбалансированного списка токенов с выделением запятых верхнего уровня.
std::vector<std::string> SplitTopLevel(std::string_view input, char delimiter);

// Удаление CSS-комментариев /* ... */ с сохранением строковых литералов.
std::string StripComments(std::string_view input);

}  // namespace style::cssparser
