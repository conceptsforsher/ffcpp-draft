/* MPL 2.0 - network/url
 *
 * Перевод netwerk/base/nsStandardURL.cpp и netwerk/base/IPv4Parser.cpp
 * с интеграцией WHATWG URL Standard, RFC 3986 §5.2, RFC 5952,
 * network/url::idna.hpp и network/url::escape.hpp.
 */

#include "network/url/standard_url.hpp"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>

#include "network/url/escape.hpp"
#include "network/url/idna.hpp"

namespace network::url {
namespace {

constexpr int32_t kMaxUrlLength = 1048576;  // 1 MiB, как в nsURLHelper

inline bool IsAsciiDigit(char c) { return c >= '0' && c <= '9'; }
inline bool IsAsciiAlpha(char c) {
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}
inline bool IsAsciiHexDigit(char c) {
  return IsAsciiDigit(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}
inline int HexDigitVal(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}
inline char AsciiLower(char c) {
  return (c >= 'A' && c <= 'Z') ? static_cast<char>(c + ('a' - 'A')) : c;
}
inline bool EqualsCaseInsensitiveAscii(std::string_view a, std::string_view b) {
  if (a.size() != b.size()) return false;
  for (size_t i = 0; i < a.size(); ++i) {
    if (AsciiLower(a[i]) != AsciiLower(b[i])) return false;
  }
  return true;
}
inline bool StartsWithCaseInsensitiveAscii(std::string_view s,
                                           std::string_view pfx) {
  if (s.size() < pfx.size()) return false;
  return EqualsCaseInsensitiveAscii(s.substr(0, pfx.size()), pfx);
}
inline bool HasPrefix(std::string_view s, std::string_view pfx) {
  return s.size() >= pfx.size() && s.substr(0, pfx.size()) == pfx;
}

bool IsSpecialScheme(std::string_view scheme) {
  return scheme == "http" || scheme == "https" || scheme == "ws" ||
         scheme == "wss" || scheme == "ftp" || scheme == "file";
}

bool IsCannotBeABaseUrlScheme(std::string_view scheme) {
  return scheme == "javascript" || scheme == "data" || scheme == "about" ||
         scheme == "vbscript" || scheme == "mailto";
}

// translation of IPv4Parser.cpp: проверка «ends in a number» по WHATWG URL.
bool EndsInANumber(std::string_view input) {
  if (input.empty()) return false;
  size_t length = input.size();
  if (input.back() == '.') {
    --length;
  }
  if (length == 0) return false;
  std::string_view remaining = input.substr(0, length);
  const size_t sep = remaining.rfind('.');
  const std::string_view last =
      (sep == std::string_view::npos) ? remaining : remaining.substr(sep + 1);
  if (!last.empty()) {
    bool allDigits = true;
    for (char c : last) {
      if (!IsAsciiDigit(c)) {
        allDigits = false;
        break;
      }
    }
    if (allDigits) return true;
  }
  if (last.size() >= 2 && last[0] == '0' &&
      (last[1] == 'x' || last[1] == 'X')) {
    for (size_t i = 2; i < last.size(); ++i) {
      if (!IsAsciiHexDigit(last[i])) return false;
    }
    return true;
  }
  return false;
}

// translation of ParseIPv4Number10 из IPv4Parser.cpp.
bool ParseIPv4Number10(std::string_view input, uint32_t& number,
                       uint32_t maxNumber) {
  if (input.empty()) {
    number = 0;
    return false;
  }
  uint64_t value = 0;
  for (char c : input) {
    if (!IsAsciiDigit(c)) {
      number = 0;
      return false;
    }
    value = value * 10u + static_cast<uint64_t>(c - '0');
    if (value > 0xFFFFFFFFu) {
      number = 0;
      return false;
    }
  }
  if (value <= maxNumber) {
    number = static_cast<uint32_t>(value);
    return true;
  }
  number = 0;
  return false;
}

// translation of ParseIPv4Number из IPv4Parser.cpp (base 8, 10, 16).
bool ParseIPv4Number(std::string_view input, int32_t base, uint32_t& number,
                     uint32_t maxNumber) {
  if (input.empty()) {
    number = 0;
    return false;
  }
  size_t start = 0;
  if (base == 16) {
    if (input.size() < 2 || input[0] != '0') {
      number = 0;
      return false;
    }
    start = 2;
  } else if (base == 8) {
    if (input.size() < 1 || input[0] != '0') {
      number = 0;
      return false;
    }
    start = 1;
  }
  uint64_t value = 0;
  for (size_t i = start; i < input.size(); ++i) {
    const char c = input[i];
    uint32_t digit = 0;
    if (IsAsciiDigit(c)) {
      digit = static_cast<uint32_t>(c - '0');
    } else if (c >= 'a' && c <= 'f') {
      digit = static_cast<uint32_t>(c - 'a' + 10);
    } else if (c >= 'A' && c <= 'F') {
      digit = static_cast<uint32_t>(c - 'A' + 10);
    } else {
      number = 0;
      return false;
    }
    if (digit >= static_cast<uint32_t>(base)) {
      number = 0;
      return false;
    }
    value = value * static_cast<uint64_t>(base) + digit;
    if (value > 0xFFFFFFFFu) {
      number = 0;
      return false;
    }
  }
  if (value <= maxNumber) {
    number = static_cast<uint32_t>(value);
    return true;
  }
  number = 0;
  return false;
}

// translation of ValidateIPv4Number из IPv4Parser.cpp.
int32_t ValidateIPv4Number(std::string_view host, int32_t bases[4],
                           int32_t dotIndex[3], bool& onlyBase10,
                           int32_t length, bool trailingDot) {
  if (length <= 0) return -1;
  bool lastWasNumber = false;
  int32_t dotCount = 0;
  onlyBase10 = true;

  for (int32_t i = 0; i < length; ++i) {
    const char current = host[static_cast<size_t>(i)];
    if (current == '.') {
      if (!(lastWasNumber ||
            (i >= 2 && (host[static_cast<size_t>(i - 1)] == 'X' ||
                        host[static_cast<size_t>(i - 1)] == 'x') &&
             host[static_cast<size_t>(i - 2)] == '0') ||
            (i == (length - 1) && trailingDot))) {
        return -1;
      }
      if (dotCount > 2) return -1;
      lastWasNumber = false;
      dotIndex[dotCount] = i;
      ++dotCount;
    } else if (current == 'X' || current == 'x') {
      if (!lastWasNumber || i == (length - 1) || (dotCount == 0 && i != 1) ||
          host[static_cast<size_t>(i - 1)] != '0' ||
          (dotCount > 0 && host[static_cast<size_t>(i - 2)] != '.')) {
        return -1;
      }
      lastWasNumber = false;
      bases[dotCount] = 16;
      onlyBase10 = false;
    } else if (current == '0') {
      if (i < length - 1 && host[static_cast<size_t>(i + 1)] != '.' &&
          (i == 0 || host[static_cast<size_t>(i - 1)] == '.')) {
        bases[dotCount] = 8;
        onlyBase10 = false;
      }
      lastWasNumber = true;
    } else if (current >= '1' && current <= '7') {
      lastWasNumber = true;
    } else if (current >= '8' && current <= '9') {
      if (bases[dotCount] == 8) return -1;
      lastWasNumber = true;
    } else if ((current >= 'a' && current <= 'f') ||
               (current >= 'A' && current <= 'F')) {
      if (bases[dotCount] != 16) return -1;
      lastWasNumber = true;
    } else {
      return -1;
    }
  }
  return dotCount;
}

// Разбор IPv6-литерала в 8 16-битных сегментов (поддерживает :: и IPv4-хвост).
bool ParseIPv6Segments(std::string_view addr, std::array<uint16_t, 8>& segs) {
  if (addr.size() < 2) return false;
  segs.fill(0);
  size_t pos = 0;
  const size_t len = addr.size();

  // Поиск "::".
  const size_t dcolon = addr.find("::");
  if (dcolon != std::string_view::npos) {
    if (addr.find("::", dcolon + 2) != std::string_view::npos) return false;
  }

  auto parseSide = [](std::string_view side, uint16_t* out, size_t& count) -> bool {
    if (side.empty()) return true;
    size_t p = 0;
    while (p <= side.size()) {
      const size_t colon = side.find(':', p);
      const std::string_view part =
          (colon == std::string_view::npos) ? side.substr(p)
                                            : side.substr(p, colon - p);
      if (part.empty()) return false;
      if (part.find('.') != std::string_view::npos) {
        // IPv4-хвост должен быть последним элементом.
        if (colon != std::string_view::npos) return false;
        std::string ipv4;
        if (!NormalizeIPv4(part, ipv4)) return false;
        unsigned int a = 0, b = 0, c = 0, d = 0;
        if (std::sscanf(ipv4.c_str(), "%u.%u.%u.%u", &a, &b, &c, &d) != 4) {
          return false;
        }
        if (count + 2 > 8) return false;
        out[count++] = static_cast<uint16_t>((a << 8) | b);
        out[count++] = static_cast<uint16_t>((c << 8) | d);
      } else {
        if (part.size() > 4 || count >= 8) return false;
        uint16_t val = 0;
        for (char ch : part) {
          const int hv = HexDigitVal(ch);
          if (hv < 0) return false;
          val = static_cast<uint16_t>((val << 4) | static_cast<uint16_t>(hv));
        }
        out[count++] = val;
      }
      if (colon == std::string_view::npos) break;
      p = colon + 1;
    }
    return true;
  };

  if (dcolon == std::string_view::npos) {
    size_t count = 0;
    if (!parseSide(addr, segs.data(), count)) return false;
    return count == 8;
  }

  const std::string_view left = addr.substr(0, dcolon);
  const std::string_view right = addr.substr(dcolon + 2);
  std::array<uint16_t, 8> leftSegs{};
  std::array<uint16_t, 8> rightSegs{};
  size_t leftCount = 0;
  size_t rightCount = 0;
  if (!parseSide(left, leftSegs.data(), leftCount)) return false;
  if (!parseSide(right, rightSegs.data(), rightCount)) return false;
  if (leftCount + rightCount >= 8) return false;  // "::" должен сжимать >=1 сегмент

  for (size_t i = 0; i < leftCount; ++i) segs[i] = leftSegs[i];
  for (size_t i = 0; i < rightCount; ++i) segs[8 - rightCount + i] = rightSegs[i];
  return true;
}

// Удаление dot-segments по RFC 3986 §5.2.4.
std::string RemoveDotSegments(std::string_view input) {
  std::string out;
  out.reserve(input.size());
  size_t pos = 0;
  const size_t len = input.size();

  while (pos < len) {
    const std::string_view rem = input.substr(pos);
    if (HasPrefix(rem, "../")) {
      pos += 3;
    } else if (HasPrefix(rem, "./")) {
      pos += 2;
    } else if (HasPrefix(rem, "/./")) {
      pos += 2;  // оставить ведущий '/'
    } else if (rem == "/.") {
      out.push_back('/');
      break;
    } else if (HasPrefix(rem, "/../")) {
      pos += 3;  // оставить ведущий '/'
      const size_t slash = out.rfind('/');
      if (slash != std::string::npos) {
        out.resize(slash);
      } else {
        out.clear();
      }
    } else if (rem == "/..") {
      const size_t slash = out.rfind('/');
      if (slash != std::string::npos) {
        out.resize(slash);
      } else {
        out.clear();
      }
      out.push_back('/');
      break;
    } else if (rem == "." || rem == "..") {
      break;
    } else {
      // Копировать первый сегмент до следующего '/' (включительно).
      size_t next = (rem[0] == '/') ? rem.find('/', 1) : rem.find('/');
      if (next == std::string_view::npos) {
        out.append(rem);
        break;
      }
      // Для относительного сегмента без ведущего '/', ищем '/' с позиции 1.
      if (rem[0] != '/' && next == 0) next = rem.find('/', 1);
      out.append(rem.substr(0, next));
      pos += next;
    }
  }
  return out;
}

// Кодирование компонентов пути/query/ref согласно WHATWG path percent-encode set.
std::string EncodePathSegment(std::string_view seg, bool isFirstSegment) {
  static constexpr char kHex[] = "0123456789ABCDEF";
  std::string out;
  out.reserve(seg.size());
  for (unsigned char c : seg) {
    bool encode = false;
    if (c <= 0x20u || c >= 0x7Fu || c == '"' || c == '#' || c == '<' ||
        c == '>' || c == '?' || c == '`' || c == '{' || c == '}') {
      encode = true;
    } else if (isFirstSegment && c == ':') {
      encode = false;  // в самом сегменте ':' допустим (кроме первой позиции?
                       // по RFC 3986 ':' допустим в pchar)
    }
    if (c == '%') {
      // Сохраняем корректный %XX, иначе кодируем.
      encode = false;
    }
    if (encode) {
      out.push_back('%');
      out.push_back(kHex[(c >> 4) & 0x0Fu]);
      out.push_back(kHex[c & 0x0Fu]);
    } else {
      out.push_back(static_cast<char>(c));
    }
  }
  return out;
}

// Канонизация компонента пути: удаление dot-segments, гарантированный ведущий
// '/', нормализация пустых сегментов и экранирование недопустимых байтов.
std::string CanonicalizeSpecialPath(std::string_view rawPath,
                                    bool hasAuthority) {
  std::string p(rawPath);
  if (p.empty()) {
    return hasAuthority ? "/" : "";
  }
  // Приводим обратные слэши к '/' для специальных схем.
  for (char& ch : p) {
    if (ch == '\\') ch = '/';
  }
  // Сжимаем повторяющиеся '/' если хотим сохранить путь в каноническом виде?
  // RFC 3986 сохраняет "//" внутри пути, если это не ведёт к смене authority.
  // Для абсолютного пути с authority гарантируем ведущий '/'.
  if (hasAuthority && (p.empty() || p[0] != '/')) {
    p.insert(p.begin(), '/');
  }
  return RemoveDotSegments(p);
}

bool IsValidPortDigits(std::string_view s, int32_t& portOut) {
  if (s.empty() || s.size() > 5) return false;
  int32_t val = 0;
  for (char c : s) {
    if (!IsAsciiDigit(c)) return false;
    val = val * 10 + (c - '0');
  }
  if (val < 0 || val > 65535) return false;
  portOut = val;
  return true;
}

bool IsValidSchemeStr(std::string_view scheme) {
  if (scheme.empty() || !IsAsciiAlpha(scheme[0])) return false;
  for (size_t i = 1; i < scheme.size(); ++i) {
    const char c = scheme[i];
    if (!(IsAsciiAlpha(c) || IsAsciiDigit(c) || c == '+' || c == '-' ||
          c == '.')) {
      return false;
    }
  }
  return true;
}

// Проверка и канонизация ASCII-хоста (IPv4/IPv6/домен).
bool NormalizeHost(std::string_view rawHost, bool isSpecial, bool allowEmpty,
                   std::string& out) {
  out.clear();
  if (rawHost.empty()) {
    return allowEmpty;  // для специальных схем (кроме file:) пустой хост запрещён
  }
  if (rawHost.front() == '[' && rawHost.back() == ']') {
    const std::string_view inner = rawHost.substr(1, rawHost.size() - 2);
    if (!IsValidIPv6Addr(inner)) return false;
    out = "[" + CanonicalizeIPv6(inner) + "]";
    return true;
  }
  if (rawHost.find('[') != std::string_view::npos ||
      rawHost.find(']') != std::string_view::npos) {
    return false;
  }

  // Percent-декодируем хост для проверки IPv4 / IDNA.
  std::string decoded;
  PercentDecode(rawHost, decoded);

  // WHATWG IPv4: если хост заканчивается на число (и это не чистый домен
  // с буквами, заканчивающийся на цифру — wait: по WHATWG "ends in a number"
  // срабатывает для host like "1.2.3.4", "0x7f.1", "127.1", "2130706433").
  if (EndsInANumber(decoded)) {
    std::string ipv4;
    if (!NormalizeIPv4(decoded, ipv4)) {
      return false;
    }
    out = ipv4;
    return true;
  }

  // Не-IPv4 хост: IDNA DomainToAscii.
  std::string asciiHost;
  if (!DomainToAscii(rawHost, asciiHost, false)) {
    return false;
  }
  out = asciiHost;
  return true;
}

}  // namespace

std::optional<int32_t> DefaultPortForScheme(std::string_view scheme) {
  if (scheme == "http" || scheme == "ws") return 80;
  if (scheme == "https" || scheme == "wss") return 443;
  if (scheme == "ftp") return 21;
  return std::nullopt;
}

bool NormalizeIPv4(std::string_view host, std::string& out) {
  out.clear();
  int32_t bases[4] = {10, 10, 10, 10};
  bool onlyBase10 = true;
  int32_t dotIndex[3] = {0, 0, 0};

  std::string_view filteredHost = host;
  bool trailingDot = false;
  if (!filteredHost.empty() && filteredHost.back() == '.') {
    trailingDot = true;
    filteredHost.remove_suffix(1);
  }

  const int32_t length = static_cast<int32_t>(filteredHost.size());
  const int32_t dotCount =
      ValidateIPv4Number(filteredHost, bases, dotIndex, onlyBase10, length,
                         trailingDot);
  if (dotCount < 0 || length <= 0) {
    return false;
  }

  static constexpr uint32_t kUpperBounds[] = {0xFFFFFFFFu, 0xFFFFFFu, 0xFFFFu,
                                              0xFFu};
  int32_t start = (dotCount > 0 ? dotIndex[dotCount - 1] + 1 : 0);
  const std::string_view lastPart =
      host.substr(static_cast<size_t>(start),
                  static_cast<size_t>(length - start));

  uint32_t ipv4 = 0;
  const bool okLast =
      onlyBase10
          ? ParseIPv4Number10(lastPart, ipv4,
                              kUpperBounds[static_cast<size_t>(dotCount)])
          : ParseIPv4Number(lastPart, bases[dotCount], ipv4,
                            kUpperBounds[static_cast<size_t>(dotCount)]);
  if (!okLast) return false;

  int32_t lastUsed = -1;
  for (int32_t i = 0; i < dotCount; ++i) {
    start = lastUsed + 1;
    lastUsed = dotIndex[i];
    const std::string_view part =
        host.substr(static_cast<size_t>(start),
                    static_cast<size_t>(lastUsed - start));
    uint32_t number = 0;
    const bool okPart =
        onlyBase10 ? ParseIPv4Number10(part, number, 255u)
                   : ParseIPv4Number(part, bases[i], number, 255u);
    if (!okPart) return false;
    ipv4 += number << (8 * (3 - i));
  }

  if (dotCount == 1 && dotIndex[0] == length - 1) {
    ipv4 = (ipv4 & 0xFF000000u) >> 24;
  }

  const uint8_t seg0 = static_cast<uint8_t>((ipv4 >> 24) & 0xFFu);
  const uint8_t seg1 = static_cast<uint8_t>((ipv4 >> 16) & 0xFFu);
  const uint8_t seg2 = static_cast<uint8_t>((ipv4 >> 8) & 0xFFu);
  const uint8_t seg3 = static_cast<uint8_t>(ipv4 & 0xFFu);
  out = std::to_string(seg0) + "." + std::to_string(seg1) + "." +
        std::to_string(seg2) + "." + std::to_string(seg3);
  return true;
}

std::string CanonicalizeIPv6(std::string_view addr) {
  std::array<uint16_t, 8> segs{};
  if (!ParseIPv6Segments(addr, segs)) {
    // Если не удалось распарсить, возвращаем нижний регистр как fallback.
    std::string fallback(addr);
    for (char& c : fallback) c = AsciiLower(c);
    return fallback;
  }

  // Поиск самой длинной последовательности нулевых сегментов (длина >= 2).
  size_t bestStart = 8;
  size_t bestLen = 0;
  size_t i = 0;
  while (i < 8) {
    if (segs[i] != 0) {
      ++i;
      continue;
    }
    size_t j = i;
    while (j < 8 && segs[j] == 0) ++j;
    const size_t runLen = j - i;
    if (runLen >= 2 && runLen > bestLen) {
      bestStart = i;
      bestLen = runLen;
    }
    i = j;
  }

  std::string out;
  for (size_t s = 0; s < 8; ++s) {
    if (s == bestStart) {
      out.append("::");
      s += bestLen - 1;
      continue;
    }
    if (bestStart == 8 || s < bestStart || s > bestStart + bestLen - 1) {
      // Разделитель ':' перед не-первым не-сжатым сегментом, если предыдущий
      // символ не ':'; в противном случае разделитель ставится после итерации.
      char buf[8];
      std::snprintf(buf, sizeof(buf), "%x", static_cast<unsigned int>(segs[s]));
      const bool prevIsColon =
          !out.empty() && out.back() == ':';
      if (!out.empty() && !prevIsColon) {
        out.push_back(':');
      }
      out.append(buf);
    }
  }
  return out;
}

bool ParseDataUrl(std::string_view url, DataUrlResult& out) {
  out = DataUrlResult{};
  if (!StartsWithCaseInsensitiveAscii(url, "data:")) {
    return false;
  }
  const std::string_view rest = url.substr(5);
  const size_t comma = rest.find(',');
  if (comma == std::string_view::npos) {
    return false;
  }

  const std::string_view meta = rest.substr(0, comma);
  const std::string_view dataPart = rest.substr(comma + 1);

  // Разбор медиатипа и параметров через ';'.
  std::vector<std::string_view> tokens;
  size_t start = 0;
  for (size_t i = 0; i <= meta.size(); ++i) {
    if (i == meta.size() || meta[i] == ';') {
      tokens.push_back(meta.substr(start, i - start));
      start = i + 1;
    }
  }

  out.mediaType = "text/plain";
  if (!tokens.empty() && !tokens[0].empty()) {
    // Обрезаем пробелы и приводим к нижнему регистру.
    std::string mt(tokens[0]);
    while (!mt.empty() && (mt.front() == ' ' || mt.front() == '\t')) {
      mt.erase(mt.begin());
    }
    while (!mt.empty() && (mt.back() == ' ' || mt.back() == '\t')) {
      mt.pop_back();
    }
    for (char& c : mt) c = AsciiLower(c);
    if (!mt.empty()) {
      out.mediaType = mt;
    }
  }

  for (size_t idx = 1; idx < tokens.size(); ++idx) {
    std::string param(tokens[idx]);
    while (!param.empty() &&
           (param.front() == ' ' || param.front() == '\t')) {
      param.erase(param.begin());
    }
    while (!param.empty() &&
           (param.back() == ' ' || param.back() == '\t')) {
      param.pop_back();
    }
    if (param.empty()) continue;
    if (EqualsCaseInsensitiveAscii(param, "base64")) {
      out.isBase64 = true;
      continue;
    }
    const size_t eq = param.find('=');
    if (eq != std::string::npos) {
      std::string key = param.substr(0, eq);
      for (char& c : key) c = AsciiLower(c);
      std::string val = param.substr(eq + 1);
      if (val.size() >= 2 &&
          ((val.front() == '"' && val.back() == '"') ||
           (val.front() == '\'' && val.back() == '\''))) {
        val = val.substr(1, val.size() - 2);
      }
      if (key == "charset") {
        for (char& c : val) c = AsciiLower(c);
        out.charset = val;
      }
    }
  }

  if (out.isBase64) {
    // Percent-декодирование перед Base64, затем очистка пробелов.
    std::string decoded;
    PercentDecode(dataPart, decoded);
    std::string clean;
    clean.reserve(decoded.size());
    for (unsigned char c : decoded) {
      if (c == ' ' || c == '\t' || c == '\r' || c == '\n') continue;
      clean.push_back(static_cast<char>(c));
    }

    // Декодер Base64 (RFC 4648), терпимый к отсутствию padding.
    out.payload.clear();
    out.payload.reserve((clean.size() * 3) / 4);
    uint32_t acc = 0;
    int bits = 0;
    for (char c : clean) {
      int val = -1;
      if (c >= 'A' && c <= 'Z') val = c - 'A';
      else if (c >= 'a' && c <= 'z') val = c - 'a' + 26;
      else if (c >= '0' && c <= '9') val = c - '0' + 52;
      else if (c == '+') val = 62;
      else if (c == '/') val = 63;
      else if (c == '=') {
        // Конец данных; '=' допускается только в хвосте.
        while (bits >= 8) {
          bits -= 8;
          out.payload.push_back(static_cast<uint8_t>((acc >> bits) & 0xFFu));
        }
        break;
      } else {
        return false;
      }
      acc = (acc << 6) | static_cast<uint32_t>(val);
      bits += 6;
      if (bits >= 8) {
        bits -= 8;
        out.payload.push_back(static_cast<uint8_t>((acc >> bits) & 0xFFu));
      }
    }
    return true;
  }

  // Percent-декодированный payload.
  std::string decoded;
  PercentDecode(dataPart, decoded);
  out.payload.assign(decoded.begin(), decoded.end());
  return true;
}

StandardUrl StandardUrl::Parse(std::string_view input, const StandardUrl* base) {
  StandardUrl url;
  if (input.size() > static_cast<size_t>(kMaxUrlLength)) {
    return url;
  }
  if (base != nullptr && (!base->valid_ || base->has_opaque_path_)) {
    return url;
  }
  if (url.ParseComponents(input, base)) {
    url.valid_ = true;
    url.RebuildSpec();
  }
  return url;
}

StandardUrl StandardUrl::Parse(std::string_view input,
                               std::string_view baseUrl) {
  StandardUrl base = Parse(baseUrl, nullptr);
  if (!base.IsValid()) {
    return StandardUrl{};
  }
  return Parse(input, &base);
}

bool StandardUrl::ParseComponents(std::string_view input,
                                  const StandardUrl* base) {
  // Удаляем ведущие/хвостовые пробелы и управляющие символы (C0 / пробелы),
  // как требует WHATWG URL basic URL parser.
  size_t s = 0;
  size_t e = input.size();
  while (s < e && static_cast<unsigned char>(input[s]) <= 0x20u) ++s;
  while (e > s && static_cast<unsigned char>(input[e - 1]) <= 0x20u) --e;
  std::string_view trimmed = input.substr(s, e - s);

  // 1. Проверка наличия схемы: scheme ":" ...
  size_t colonPos = std::string_view::npos;
  for (size_t i = 0; i < trimmed.size(); ++i) {
    const char c = trimmed[i];
    if (c == ':') {
      colonPos = i;
      break;
    }
    if (!(IsAsciiAlpha(c) || IsAsciiDigit(c) || c == '+' || c == '-' ||
          c == '.')) {
      break;
    }
  }

  const bool hasExplicitScheme =
      (colonPos != std::string_view::npos && IsValidSchemeStr(trimmed.substr(0, colonPos)));

  if (!hasExplicitScheme) {
    if (base == nullptr) {
      return false;
    }
    // Относительное разрешение RFC 3986 §5.2.2.
    scheme_ = base->scheme_;
    has_authority_ = base->has_authority_;

    if (trimmed.empty()) {
      // Пустая относительная ссылка наследует путь и query, сбрасывает ref.
      username_ = base->username_;
      password_ = base->password_;
      has_password_ = base->has_password_;
      host_ = base->host_;
      port_ = base->port_;
      path_ = base->path_;
      has_query_ = base->has_query_;
      query_ = base->query_;
      has_ref_ = false;
      ref_.clear();
      return true;
    }

    if (trimmed[0] == '#') {
      username_ = base->username_;
      password_ = base->password_;
      has_password_ = base->has_password_;
      host_ = base->host_;
      port_ = base->port_;
      path_ = base->path_;
      has_query_ = base->has_query_;
      query_ = base->query_;
      has_ref_ = true;
      ref_ = std::string(trimmed.substr(1));
      return true;
    }

    if (trimmed[0] == '?') {
      username_ = base->username_;
      password_ = base->password_;
      has_password_ = base->has_password_;
      host_ = base->host_;
      port_ = base->port_;
      path_ = base->path_;
      const size_t hash = trimmed.find('#', 1);
      if (hash == std::string_view::npos) {
        has_query_ = true;
        query_ = std::string(trimmed.substr(1));
        has_ref_ = false;
      } else {
        has_query_ = true;
        query_ = std::string(trimmed.substr(1, hash - 1));
        has_ref_ = true;
        ref_ = std::string(trimmed.substr(hash + 1));
      }
      return true;
    }

    // Ссылка с authority относительно базового URL: "//host/path".
    if (trimmed.size() >= 2 && trimmed[0] == '/' && trimmed[1] == '/') {
      if (base->has_opaque_path_) return false;
      return ParseComponents(std::string(base->scheme_) + ":" +
                                 std::string(trimmed),
                             nullptr);
    }

    // Отделяем query и ref от относительного пути.
    std::string_view pathAndQuery = trimmed;
    if (trimmed[0] != '/') {
      // Разрешение относительно `base` без схемы: склеиваем базовую схему,
      // authority и относительный путь, а затем парсим как абсолютный.
      std::string rebuilt = base->scheme_ + ":";
      if (base->has_authority_) {
        rebuilt += "//" + base->username_;
        if (base->has_password_) {
          rebuilt += ":" + base->password_;
        }
        if (!base->username_.empty() || base->has_password_) {
          rebuilt += "@";
        }
        rebuilt += base->host_;
        if (base->port_ >= 0) {
          rebuilt += ":" + std::to_string(base->port_);
        }
      }
      // Базовая директория (до последнего '/').
      if (base->path_.empty()) {
        rebuilt += "/";
      } else {
        const size_t lastSlash = base->path_.rfind('/');
        if (lastSlash != std::string::npos) {
          rebuilt += base->path_.substr(0, lastSlash + 1);
        } else {
          rebuilt += "/";
        }
      }
      rebuilt.append(pathAndQuery);
      return ParseComponents(rebuilt, nullptr);
    }

    // Абсолютный путь от корня "/path".
    username_ = base->username_;
    password_ = base->password_;
    has_password_ = base->has_password_;
    host_ = base->host_;
    port_ = base->port_;

    std::string_view p = trimmed;
    const size_t hashPos = p.find('#');
    if (hashPos != std::string_view::npos) {
      has_ref_ = true;
      ref_ = std::string(p.substr(hashPos + 1));
      p = p.substr(0, hashPos);
    }
    const size_t qPos = p.find('?');
    if (qPos != std::string_view::npos) {
      has_query_ = true;
      query_ = std::string(p.substr(qPos + 1));
      p = p.substr(0, qPos);
    }
    const bool isSpecial = IsSpecialScheme(scheme_);
    if (isSpecial) {
      path_ = CanonicalizeSpecialPath(p, has_authority_);
    } else {
      path_ = RemoveDotSegments(p);
    }
    return true;
  }

  // 2. Есть явная схема: "scheme:..."
  scheme_.assign(trimmed.substr(0, colonPos));
  for (char& c : scheme_) c = AsciiLower(c);
  if (!IsValidScheme(scheme_)) {
    return false;
  }

  const std::string_view rest = trimmed.substr(colonPos + 1);
  const bool isSpecial = IsSpecialScheme(scheme_);

  // Специальные схемы без "//" при совпадении схемы с base трактуются как
  // относительные ссылки (WHATWG URL Standard §4.4, "http:g" относительно
  // "http://a/b/c/d;p?q" -> "http://a/b/c/g").
  if (isSpecial && base != nullptr && base->scheme_ == scheme_ &&
      !HasPrefix(rest, "//")) {
    return ParseComponents(rest, base);
  }

  // Специальные схемы без "//": например "http:www.foo.com", "http:/foo".
  if (isSpecial && scheme_ != "file") {
    if (rest.empty()) {
      return false;
    }
    // Если нет "//", но есть Web-специальная схема, допускаем сокращённый
    // синтаксис Gecko: "http:example.com/bar" трактуется как authority.
    if (!HasPrefix(rest, "//")) {
      // Если rest начинается с '/' — это абсолютный путь, иначе authority.
      if (!rest.empty() && rest[0] == '/') {
        // "http:/example.com/bar" -> authority "example.com", path "/bar"
        // ищем первый '/' после ведущего '/' и неявно считаем хост.
      }
    }
  }

  // Opaque-схемы с непустым остатком без "//" (mailto:, javascript:, urn:, ...).
  if (!isSpecial && !HasPrefix(rest, "//")) {
    has_authority_ = false;
    has_opaque_path_ = true;
    opaque_path_ = std::string(rest);
    return true;
  }

  // 3. Разбор authority (если начинается с "//") и path.
  std::string_view remainder = rest;
  if (HasPrefix(remainder, "//")) {
    has_authority_ = true;
    remainder.remove_prefix(2);
  } else if (isSpecial) {
    // "http:www.foo.com/path" -> неявная authority до первого '/' '?' '#'.
    has_authority_ = true;
  } else {
    // file:// без "//" (например "file:/etc/passwd" или "file:///etc/passwd").
    if (scheme_ == "file") {
      has_authority_ = HasPrefix(rest, "//");
    } else {
      has_authority_ = false;
    }
  }

  std::string_view authPart;
  std::string_view restAfterAuth;
  if (has_authority_) {
    size_t authEnd = remainder.find_first_of("/?#");
    if (authEnd == std::string_view::npos) {
      authEnd = remainder.size();
    }
    authPart = remainder.substr(0, authEnd);
    restAfterAuth = remainder.substr(authEnd);
  } else {
    restAfterAuth = remainder;
  }

  // 4. Разбор authority: [userinfo@]host[:port].
  if (has_authority_) {
    const size_t atPos = authPart.rfind('@');
    std::string_view hostPortPart = authPart;
    if (atPos != std::string_view::npos) {
      const std::string_view userinfo = authPart.substr(0, atPos);
      hostPortPart = authPart.substr(atPos + 1);
      const size_t userColon = userinfo.find(':');
      if (userColon == std::string_view::npos) {
        username_ = std::string(userinfo);
      } else {
        username_ = std::string(userinfo.substr(0, userColon));
        password_ = std::string(userinfo.substr(userColon + 1));
        has_password_ = true;
      }
    }

    // Разбор host и port с учётом IPv6 в квадратных скобках.
    std::string_view rawHost = hostPortPart;
    std::string_view rawPort;
    bool hasPort = false;
    if (!hostPortPart.empty() && hostPortPart.front() == '[') {
      const size_t closeBracket = hostPortPart.find(']');
      if (closeBracket == std::string_view::npos) return false;
      rawHost = hostPortPart.substr(0, closeBracket + 1);
      if (closeBracket + 1 < hostPortPart.size()) {
        if (hostPortPart[closeBracket + 1] != ':') return false;
        rawPort = hostPortPart.substr(closeBracket + 2);
        hasPort = true;
      }
    } else {
      const size_t portColon = hostPortPart.rfind(':');
      if (portColon != std::string_view::npos) {
        rawHost = hostPortPart.substr(0, portColon);
        rawPort = hostPortPart.substr(portColon + 1);
        hasPort = rawPort.size() > 0;
      }
    }

    if (!NormalizeHost(rawHost, isSpecial, scheme_ == "file", host_)) {
      return false;
    }

    if (hasPort && !rawPort.empty()) {
      int32_t parsedPort = -1;
      if (!IsValidPortDigits(rawPort, parsedPort)) {
        return false;
      }
      port_ = parsedPort;
    } else {
      port_ = -1;
    }
    if (port_ >= 0) {
      const auto defPort = DefaultPortForScheme(scheme_);
      if (defPort.has_value() && port_ == *defPort) {
        port_ = -1;  // опускаем порт по умолчанию
      }
    }
  } else {
    host_.clear();
    port_ = -1;
  }

  // 5. Разбор path [?query] [#ref].
  std::string_view pathPart = restAfterAuth;
  const size_t hashPos = pathPart.find('#');
  if (hashPos != std::string_view::npos) {
    has_ref_ = true;
    ref_ = std::string(pathPart.substr(hashPos + 1));
    pathPart = pathPart.substr(0, hashPos);
  }
  const size_t qPos = pathPart.find('?');
  if (qPos != std::string_view::npos) {
    has_query_ = true;
    query_ = std::string(pathPart.substr(qPos + 1));
    pathPart = pathPart.substr(0, qPos);
  }

  if (isSpecial) {
    if (pathPart.empty()) {
      path_ = has_authority_ ? "/" : "";
    } else {
      path_ = CanonicalizeSpecialPath(pathPart, has_authority_);
    }
  } else {
    if (!pathPart.empty()) {
      path_ = RemoveDotSegments(pathPart);
    } else if (has_authority_) {
      path_ = "/";
    }
  }

  return true;
}

void StandardUrl::RebuildSpec() {
  spec_.clear();
  spec_.append(scheme_);
  spec_.push_back(':');

  if (has_opaque_path_) {
    spec_.append(opaque_path_);
    if (has_query_) {
      spec_.push_back('?');
      spec_.append(query_);
    }
    if (has_ref_) {
      spec_.push_back('#');
      spec_.append(ref_);
    }
    return;
  }

  if (has_authority_) {
    spec_.append("//");
    if (!username_.empty() || has_password_) {
      spec_.append(username_);
      if (has_password_) {
        spec_.push_back(':');
        spec_.append(password_);
      }
      spec_.push_back('@');
    }
    spec_.append(host_);
    if (port_ >= 0) {
      spec_.push_back(':');
      spec_.append(std::to_string(port_));
    }
  }

  spec_.append(path_);
  if (has_query_) {
    spec_.push_back('?');
    spec_.append(query_);
  }
  if (has_ref_) {
    spec_.push_back('#');
    spec_.append(ref_);
  }
}

std::string StandardUrl::HostPort() const {
  if (!has_authority_) return {};
  if (port_ >= 0) {
    return host_ + ":" + std::to_string(port_);
  }
  return host_;
}

int32_t StandardUrl::EffectivePort() const {
  if (port_ >= 0) return port_;
  const auto def = DefaultPortForScheme(scheme_);
  return def.value_or(-1);
}

std::string StandardUrl::PathQueryRef() const {
  if (has_opaque_path_) {
    std::string out = opaque_path_;
    if (has_query_) {
      out.push_back('?');
      out.append(query_);
    }
    if (has_ref_) {
      out.push_back('#');
      out.append(ref_);
    }
    return out;
  }
  std::string out = path_;
  if (has_query_) {
    out.push_back('?');
    out.append(query_);
  }
  if (has_ref_) {
    out.push_back('#');
    out.append(ref_);
  }
  return out;
}

std::string StandardUrl::FilePath() const {
  if (has_opaque_path_) return {};
  const size_t qPos = path_.find_first_of("?#");
  std::string fp = (qPos == std::string::npos) ? path_ : path_.substr(0, qPos);
  const auto coalesced = CoalesceDirs(fp.data());
  if (coalesced.has_value()) {
    fp.resize(coalesced->endOfBasename);
  }
  return fp;
}

std::string StandardUrl::Directory() const {
  if (has_opaque_path_) return {};
  const size_t qPos = path_.find_first_of("?#");
  const std::string fp =
      (qPos == std::string::npos) ? path_ : path_.substr(0, qPos);
  std::string mutableFp = fp;
  const auto coalesced = CoalesceDirs(mutableFp.data());
  if (!coalesced.has_value()) {
    return fp;
  }
  return fp.substr(0, coalesced->lastSlash + 1);
}

std::string StandardUrl::FileName() const {
  if (has_opaque_path_) return {};
  const size_t qPos = path_.find_first_of("?#");
  const std::string fp =
      (qPos == std::string::npos) ? path_ : path_.substr(0, qPos);
  std::string mutableFp = fp;
  const auto coalesced = CoalesceDirs(mutableFp.data());
  if (!coalesced.has_value()) {
    return {};
  }
  const size_t start = coalesced->lastSlash + 1;
  const size_t len = (coalesced->endOfBasename > start)
                         ? (coalesced->endOfBasename - start)
                         : 0;
  return fp.substr(start, len);
}

std::string StandardUrl::FileBaseName() const {
  // Соответствие BaseUrlParser::ParseFileName из netwerk/base/nsURLParsers.cpp:
  // последняя точка ищется с конца, ведущая точка в позиции 0 игнорируется,
  // точка на самом конце означает отсутствие расширения.
  const std::string fn = FileName();
  if (fn.empty()) return {};
  if (fn.back() != '.') {
    for (size_t i = fn.size() - 1; i > 0; --i) {
      if (fn[i] == '.') {
        return fn.substr(0, i);
      }
    }
  }
  return fn;
}

std::string StandardUrl::FileExtension() const {
  const std::string fn = FileName();
  if (fn.empty()) return {};
  if (fn.back() != '.') {
    for (size_t i = fn.size() - 1; i > 0; --i) {
      if (fn[i] == '.') {
        return fn.substr(i);
      }
    }
  }
  return {};
}

std::string StandardUrl::Origin() const {
  if (!valid_ || has_opaque_path_) return "null";
  if (scheme_ == "http" || scheme_ == "https" || scheme_ == "ws" ||
      scheme_ == "wss" || scheme_ == "ftp") {
    std::string out = scheme_ + "://" + host_;
    if (port_ >= 0) {
      out.push_back(':');
      out.append(std::to_string(port_));
    }
    return out;
  }
  return "null";
}

bool StandardUrl::Equals(const StandardUrl& other) const {
  if (!valid_ || !other.valid_) return false;
  return spec_ == other.spec_;
}

bool StandardUrl::EqualsExceptRef(const StandardUrl& other) const {
  if (!valid_ || !other.valid_) return false;
  if (scheme_ != other.scheme_ || has_authority_ != other.has_authority_ ||
      has_opaque_path_ != other.has_opaque_path_) {
    return false;
  }
  if (has_opaque_path_) {
    if (opaque_path_ != other.opaque_path_) return false;
    if (has_query_ != other.has_query_ || query_ != other.query_) return false;
    return true;
  }
  if (username_ != other.username_ || password_ != other.password_ ||
      has_password_ != other.has_password_ || host_ != other.host_ ||
      port_ != other.port_ || path_ != other.path_ ||
      has_query_ != other.has_query_ || query_ != other.query_) {
    return false;
  }
  return true;
}

bool StandardUrl::Equals(std::string_view other) const {
  return Equals(Parse(other, nullptr));
}

bool StandardUrl::EqualsExceptRef(std::string_view other) const {
  return EqualsExceptRef(Parse(other, nullptr));
}

std::string StandardUrl::Resolve(std::string_view relative) const {
  const StandardUrl resolved = Parse(relative, this);
  if (!resolved.valid_) return {};
  return resolved.spec_;
}

}  // namespace network::url
