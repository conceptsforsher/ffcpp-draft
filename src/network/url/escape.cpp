/* MPL 2.0 - network/url
 *
 * Перевод netwerk/base/nsEscape.cpp.
 * Реализует таблицу безопасных символов для маск экранирования Gecko и
 * функции EscapeCount, EscapeURL, UnescapeURL, EscapeHtml.
 */

#include "network/url/escape.hpp"

#include <array>

namespace network::url {
namespace {

constexpr char kHexUpper[] = "0123456789ABCDEF";

constexpr bool IsAsciiControl(unsigned char c) {
  return c < 0x20u || c == 0x7Fu;
}

constexpr int HexValue(unsigned char c) {
  if (c >= '0' && c <= '9') {
    return static_cast<int>(c - '0');
  }
  if (c >= 'a' && c <= 'f') {
    return static_cast<int>(c - 'a') + 10;
  }
  if (c >= 'A' && c <= 'F') {
    return static_cast<int>(c - 'A') + 10;
  }
  return -1;
}

constexpr bool IsHexDigit(unsigned char c) { return HexValue(c) >= 0; }

// Классы символов RFC 3986.
constexpr bool IsUnreserved(unsigned char c) {
  return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
         (c >= '0' && c <= '9') || c == '-' || c == '.' || c == '_' ||
         c == '~';
}

constexpr bool IsSubDelim(unsigned char c) {
  switch (c) {
    case '!':
    case '$':
    case '&':
    case '\'':
    case '(':
    case ')':
    case '*':
    case '+':
    case ',':
    case ';':
    case '=':
      return true;
    default:
      return false;
  }
}

// Таблица классов символов по контекстам nsEscape.cpp.
// Для каждого байта 0..255 задаётся битовая маска контекстов Esc*,
// в которых этот байт разрешён без процентного кодирования.
// Символы ' ', управление (< 0x20, 0x7F) и не-ASCII (>= 0x80) в таблице
// нулевые и обрабатываются отдельными ветками.
constexpr std::array<uint32_t, 256> MakeCharClassTable() {
  std::array<uint32_t, 256> table{};
  for (unsigned int c = 0; c < 256u; ++c) {
    const auto uc = static_cast<unsigned char>(c);
    if (IsAsciiControl(uc) || uc >= 0x80u || uc == ' ') {
      table[c] = 0u;
    } else if (IsUnreserved(uc)) {
      table[c] = EscScheme | EscUsername | EscPassword | EscHost | EscDirectory |
                 EscFileBaseName | EscFileExtension | EscQuery | EscRef |
                 EscMinimal | EscAlwaysCopy;
    } else if (uc == '+' || uc == '-' || uc == '.') {
      table[c] = EscScheme | EscUsername | EscPassword | EscHost | EscDirectory |
                 EscFileBaseName | EscFileExtension | EscQuery | EscRef |
                 EscMinimal | EscAlwaysCopy;
    } else if (IsSubDelim(uc)) {
      table[c] = EscUsername | EscPassword | EscHost | EscDirectory |
                 EscFileBaseName | EscFileExtension | EscQuery | EscRef |
                 EscMinimal;
    } else if (uc == ':') {
      table[c] = EscPassword | EscHost | EscDirectory | EscFileBaseName |
                 EscFileExtension | EscQuery | EscRef;
    } else if (uc == '@') {
      table[c] = EscDirectory | EscFileBaseName | EscFileExtension | EscQuery |
                 EscRef;
    } else if (uc == '/') {
      table[c] = EscDirectory | EscQuery | EscRef;
    } else if (uc == '?') {
      table[c] = EscQuery | EscRef;
    } else if (uc == '[' || uc == ']') {
      table[c] = EscHost;
    } else {
      table[c] = 0u;
    }
  }
  return table;
}

constexpr std::array<uint32_t, 256> kCharClassTable = MakeCharClassTable();

// Определяет, нужно ли процентно закодировать байт `c` при заданной маске.
inline bool NeedsEscaping(unsigned char c, uint32_t mask, bool nextIsHex) {
  // EscAlwaysCopy копирует вход как есть, но управляющие символы и
  // неэкранированный '%' всё равно обрабатываются по общим правилам Gecko.
  if (mask & EscAlwaysCopy) {
    if (IsAsciiControl(c)) {
      return !(mask & EscSkipControl);
    }
    return false;
  }

  // Управляющие символы всегда экранируются, если не задан EscSkipControl.
  if (IsAsciiControl(c)) {
    return !(mask & EscSkipControl);
  }

  // Некорректный одиночный '%' или принудительное экранирование '%'.
  if (c == '%') {
    if (!(mask & EscForced) && nextIsHex) {
      return false;
    }
    return true;
  }

  // Символы >= 0x80.
  if (c >= 0x80u) {
    if (mask & EscOnlyASCII) {
      return false;
    }
    return true;
  }

  // Режим EscOnlyNonASCII: ASCII-байты (кроме управления) не кодируются.
  if (mask & EscOnlyNonASCII) {
    return false;
  }

  // Явное экранирование двоеточия.
  if (c == ':' && (mask & EscColon)) {
    return true;
  }

  // Пробел: в EscMinimal с EscSpaces кодируется как %20, иначе — экранируется
  // всегда (в RFC 3986 пробел всегда записывается как %20).
  if (c == ' ') {
    return (mask & EscSpaces) != 0 || (mask & EscMinimal) == 0;
  }

  const uint32_t contextMask =
      mask & ~(EscAlwaysCopy | EscForced | EscOnlyASCII | EscOnlyNonASCII |
               EscColon | EscSkipControl | EscSpaces);

  if (contextMask == 0) {
    // Маска без явного контекста: копируются только unreserved-символы.
    return (kCharClassTable[c] & EscScheme) == 0;
  }

  // Если символ разрешён хотя бы в одном из выбранных контекстов — копируем.
  return (kCharClassTable[c] & contextMask) == 0;
}

}  // namespace

size_t EscapeCount(std::string_view str, uint32_t mask) {
  size_t count = 0;
  const size_t len = str.size();
  for (size_t i = 0; i < len; ++i) {
    const auto c = static_cast<unsigned char>(str[i]);
    if (IsAsciiControl(c) && (mask & EscSkipControl)) {
      continue;
    }
    const bool nextIsHex =
        (i + 2 < len) &&
        IsHexDigit(static_cast<unsigned char>(str[i + 1])) &&
        IsHexDigit(static_cast<unsigned char>(str[i + 2]));
    if (NeedsEscaping(c, mask, nextIsHex)) {
      count += 3;
    } else {
      count += 1;
    }
  }
  return count;
}

void EscapeURL(std::string_view str, uint32_t mask, std::string& out) {
  out.clear();
  out.reserve(EscapeCount(str, mask));

  const size_t len = str.size();
  for (size_t i = 0; i < len; ++i) {
    const auto c = static_cast<unsigned char>(str[i]);
    if (IsAsciiControl(c) && (mask & EscSkipControl)) {
      continue;
    }

    // Если не задан EscForced и перед нами корректное %XX-кодирование,
    // копируем три байта без повторного экранирования.
    if (c == '%' && !(mask & EscForced) && !(mask & EscAlwaysCopy) &&
        i + 2 < len && IsHexDigit(static_cast<unsigned char>(str[i + 1])) &&
        IsHexDigit(static_cast<unsigned char>(str[i + 2]))) {
      out.append(str.substr(i, 3));
      i += 2;
      continue;
    }

    const bool nextIsHex =
        (i + 2 < len) &&
        IsHexDigit(static_cast<unsigned char>(str[i + 1])) &&
        IsHexDigit(static_cast<unsigned char>(str[i + 2]));
    if (NeedsEscaping(c, mask, nextIsHex)) {
      out.push_back('%');
      out.push_back(kHexUpper[(c >> 4) & 0x0Fu]);
      out.push_back(kHexUpper[c & 0x0Fu]);
    } else {
      out.push_back(static_cast<char>(c));
    }
  }
}

std::string EscapeURL(std::string_view str, uint32_t mask) {
  std::string out;
  EscapeURL(str, mask, out);
  return out;
}

size_t UnescapeCount(std::string_view str, uint32_t mask) {
  size_t count = 0;
  const size_t len = str.size();
  for (size_t i = 0; i < len; ++i) {
    const auto c = static_cast<unsigned char>(str[i]);
    if (c == '%' && i + 2 < len) {
      const int hi = HexValue(static_cast<unsigned char>(str[i + 1]));
      const int lo = HexValue(static_cast<unsigned char>(str[i + 2]));
      if (hi >= 0 && lo >= 0) {
        const auto value = static_cast<unsigned char>((hi << 4) | lo);
        const bool allowAscii = !(mask & EscOnlyNonASCII);
        const bool allowNonAscii = !(mask & EscOnlyASCII);
        if ((value < 0x80u && allowAscii) || (value >= 0x80u && allowNonAscii)) {
          // В Gecko UnescapeURL пропускает нулевые байты при вычислении
          // C-строки; для std::string сохраняем побайтовую длину.
          ++count;
          i += 2;
          continue;
        }
      }
    }
    ++count;
  }
  return count;
}

void UnescapeURL(std::string_view str, uint32_t mask, std::string& out) {
  out.clear();
  out.reserve(UnescapeCount(str, mask));

  const size_t len = str.size();
  for (size_t i = 0; i < len; ++i) {
    const auto c = static_cast<unsigned char>(str[i]);
    if (c == '%' && i + 2 < len) {
      const int hi = HexValue(static_cast<unsigned char>(str[i + 1]));
      const int lo = HexValue(static_cast<unsigned char>(str[i + 2]));
      if (hi >= 0 && lo >= 0) {
        const auto value = static_cast<unsigned char>((hi << 4) | lo);
        const bool allowAscii = !(mask & EscOnlyNonASCII);
        const bool allowNonAscii = !(mask & EscOnlyASCII);
        if ((value < 0x80u && allowAscii) || (value >= 0x80u && allowNonAscii)) {
          out.push_back(static_cast<char>(value));
          i += 2;
          continue;
        }
      }
    }
    out.push_back(static_cast<char>(c));
  }
}

std::string UnescapeURL(std::string_view str, uint32_t mask) {
  std::string out;
  UnescapeURL(str, mask, out);
  return out;
}

void EscapeHtml(std::string_view str, std::string& out) {
  out.clear();
  out.reserve(str.size());
  for (char ch : str) {
    switch (ch) {
      case '&':
        out.append("&amp;");
        break;
      case '<':
        out.append("&lt;");
        break;
      case '>':
        out.append("&gt;");
        break;
      case '"':
        out.append("&quot;");
        break;
      case '\'':
        out.append("&#39;");
        break;
      default:
        out.push_back(ch);
        break;
    }
  }
}

std::string EscapeHtml(std::string_view str) {
  std::string out;
  EscapeHtml(str, out);
  return out;
}

}  // namespace network::url
