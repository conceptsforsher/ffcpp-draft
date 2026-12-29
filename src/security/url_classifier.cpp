/* MPL 2.0 - security/url_classifier
 *
 * Реализация канонизации URL, генерации host/path expressions, Rice-Golomb
 * декодера/энкодера и сервиса классификации Google Safe Browsing v4.
 */
#include "security/url_classifier.hpp"

#include <algorithm>
#include <cstring>
#include <limits>
#include <optional>

#include "security/webcrypto.hpp"

namespace security::safebrowsing {

namespace {

inline int HexNibble(unsigned char c) noexcept {
  if (c >= '0' && c <= '9') return static_cast<int>(c - '0');
  if (c >= 'a' && c <= 'f') return static_cast<int>(c - 'a' + 10);
  if (c >= 'A' && c <= 'F') return static_cast<int>(c - 'A' + 10);
  return -1;
}

std::string ToLowerAscii(std::string_view s) {
  std::string out;
  out.reserve(s.size());
  for (unsigned char c : s) {
    if (c >= 'A' && c <= 'Z') {
      out.push_back(static_cast<char>(c - 'A' + 'a'));
    } else {
      out.push_back(static_cast<char>(c));
    }
  }
  return out;
}

std::string TrimHttpWs(std::string_view s) {
  size_t start = 0;
  size_t end = s.size();
  while (start < end && static_cast<unsigned char>(s[start]) <= 32) {
    ++start;
  }
  while (end > start && static_cast<unsigned char>(s[end - 1]) <= 32) {
    --end;
  }
  return std::string(s.substr(start, end - start));
}

// Однократное percent-декодирование (%XX -> байт). Некорректные % оставляются как есть.
std::string PercentDecodeOnce(std::string_view s) {
  std::string out;
  out.reserve(s.size());
  size_t i = 0;
  while (i < s.size()) {
    if (s[i] == '%' && i + 2 < s.size()) {
      int hi = HexNibble(static_cast<unsigned char>(s[i + 1]));
      int lo = HexNibble(static_cast<unsigned char>(s[i + 2]));
      if (hi >= 0 && lo >= 0) {
        out.push_back(static_cast<char>((hi << 4) | lo));
        i += 3;
        continue;
      }
    }
    out.push_back(s[i]);
    ++i;
  }
  return out;
}

// Циклическое percent-декодирование до стабилизации (не более 16 итераций).
std::string PercentDecodeFully(std::string_view s) {
  std::string current(s);
  for (int iter = 0; iter < 16; ++iter) {
    if (current.find('%') == std::string::npos) {
      break;
    }
    std::string next = PercentDecodeOnce(current);
    if (next == current) {
      break;
    }
    current = std::move(next);
  }
  return current;
}

// Повторное percent-экранирование байт <= 32, >= 127, '#', '%' в верхнем регистре %XX.
std::string PercentEscapeCanonical(std::string_view s) {
  static constexpr char kUpperHex[] = "0123456789ABCDEF";
  std::string out;
  out.reserve(s.size() + 16);
  for (unsigned char c : s) {
    if (c <= 32 || c >= 127 || c == '#' || c == '%') {
      out.push_back('%');
      out.push_back(kUpperHex[(c >> 4) & 0x0F]);
      out.push_back(kUpperHex[c & 0x0F]);
    } else {
      out.push_back(static_cast<char>(c));
    }
  }
  return out;
}

// Разбор неотрицательного целого в системе счисления base (2..36) без overflow.
bool ParseDigitsBase(std::string_view s, unsigned base, uint64_t& out) noexcept {
  if (s.empty()) return false;
  uint64_t value = 0;
  for (unsigned char c : s) {
    int digit = HexNibble(c);
    if (digit < 0 || static_cast<unsigned>(digit) >= base) {
      return false;
    }
    const uint64_t ub = base;
    const uint64_t ud = static_cast<uint64_t>(digit);
    if (value > (std::numeric_limits<uint64_t>::max() - ud) / ub) {
      return false;
    }
    value = value * ub + ud;
  }
  out = value;
  return true;
}

// Разбор IPv4-адреса по правилам Google URL / Safe Browsing v4:
// 1..4 компонента в десятичной, восьмеричной (0xxx) или шестнадцатеричной (0xXX) записи.
bool ParseIpv4Host(std::string_view host, std::array<uint8_t, 4>& outIp) noexcept {
  if (host.empty() || host.front() == '[') return false;

  std::vector<std::string_view> parts;
  size_t pos = 0;
  while (pos <= host.size()) {
    size_t dot = host.find('.', pos);
    if (dot == std::string_view::npos) {
      parts.push_back(host.substr(pos));
      break;
    }
    parts.push_back(host.substr(pos, dot - pos));
    pos = dot + 1;
  }

  if (parts.empty() || parts.size() > 4) return false;
  for (std::string_view p : parts) {
    if (p.empty()) return false;
  }

  uint64_t nums[4] = {0, 0, 0, 0};
  const size_t count = parts.size();

  for (size_t idx = 0; idx < count; ++idx) {
    std::string_view p = parts[idx];
    uint64_t val = 0;
    bool ok = false;

    if (p.size() >= 2 && p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) {
      std::string_view digits = p.substr(2);
      if (digits.empty()) {
        val = 0;
        ok = true;
      } else {
        ok = ParseDigitsBase(digits, 16, val);
      }
    } else if (p.size() >= 2 && p[0] == '0') {
      ok = ParseDigitsBase(p.substr(1), 8, val);
    } else {
      ok = ParseDigitsBase(p, 10, val);
    }

    if (!ok) return false;

    bool isLast = (idx + 1 == count);
    if (!isLast) {
      if (val > 255ULL) return false;
    } else {
      uint64_t maxLast = 0xFFFFFFFFULL;
      if (count == 2) {
        maxLast = 0xFFFFFFULL;
      } else if (count == 3) {
        maxLast = 0xFFFFULL;
      } else if (count == 4) {
        maxLast = 0xFFULL;
      }
      if (val > maxLast) return false;
    }
    nums[idx] = val;
  }

  if (count == 4) {
    outIp[0] = static_cast<uint8_t>(nums[0]);
    outIp[1] = static_cast<uint8_t>(nums[1]);
    outIp[2] = static_cast<uint8_t>(nums[2]);
    outIp[3] = static_cast<uint8_t>(nums[3]);
    return true;
  }
  if (count == 3) {
    outIp[0] = static_cast<uint8_t>(nums[0]);
    outIp[1] = static_cast<uint8_t>(nums[1]);
    outIp[2] = static_cast<uint8_t>((nums[2] >> 8) & 0xFFULL);
    outIp[3] = static_cast<uint8_t>(nums[2] & 0xFFULL);
    return true;
  }
  if (count == 2) {
    outIp[0] = static_cast<uint8_t>(nums[0]);
    outIp[1] = static_cast<uint8_t>((nums[1] >> 16) & 0xFFULL);
    outIp[2] = static_cast<uint8_t>((nums[1] >> 8) & 0xFFULL);
    outIp[3] = static_cast<uint8_t>(nums[1] & 0xFFULL);
    return true;
  }
  outIp[0] = static_cast<uint8_t>((nums[0] >> 24) & 0xFFULL);
  outIp[1] = static_cast<uint8_t>((nums[0] >> 16) & 0xFFULL);
  outIp[2] = static_cast<uint8_t>((nums[0] >> 8) & 0xFFULL);
  outIp[3] = static_cast<uint8_t>(nums[0] & 0xFFULL);
  return true;
}

// Нормализация хоста: нижний регистр, удаление ведущих/хвостовых точек,
// замена последовательных '..' на '.', нормализация IPv4 (dec/oct/hex).
std::string NormalizeHost(std::string_view rawHost, bool& isIpOut) {
  isIpOut = false;
  std::string lower = ToLowerAscii(rawHost);

  // IPv6-литерал [::1]
  if (!lower.empty() && lower.front() == '[' && lower.back() == ']') {
    isIpOut = true;
    return lower;
  }

  // Удаление ведущих и хвостовых точек
  size_t start = 0;
  while (start < lower.size() && lower[start] == '.') ++start;
  size_t end = lower.size();
  while (end > start && lower[end - 1] == '.') --end;
  std::string trimmed = lower.substr(start, end - start);

  // Замена последовательных '..' на '.'
  std::string collapsed;
  collapsed.reserve(trimmed.size());
  for (char c : trimmed) {
    if (c == '.' && !collapsed.empty() && collapsed.back() == '.') {
      continue;
    }
    collapsed.push_back(c);
  }

  if (collapsed.empty()) {
    return collapsed;
  }

  // Нормализация IPv4-хостов (2130706433, 0177.0.0.1, 0x7f.0.0.1, 127.1 и т.д.)
  if (!collapsed.empty() && collapsed.front() != '[') {
    std::array<uint8_t, 4> ip{};
    if (ParseIpv4Host(collapsed, ip)) {
      isIpOut = true;
      std::string out;
      out.reserve(15);
      out += std::to_string(ip[0]);
      out.push_back('.');
      out += std::to_string(ip[1]);
      out.push_back('.');
      out += std::to_string(ip[2]);
      out.push_back('.');
      out += std::to_string(ip[3]);
      return out;
    }
  }

  return collapsed;
}

// Разрешение '.' и '..' в сегментах пути (без выхода выше корня).
std::string ResolveUrlPath(std::string_view path) {
  if (path.empty()) return "/";

  std::vector<std::string_view> segments;
  segments.reserve(16);

  size_t pos = 0;
  while (pos < path.size()) {
    while (pos < path.size() && path[pos] == '/') ++pos;
    if (pos >= path.size()) break;
    size_t next = path.find('/', pos);
    std::string_view seg =
        (next == std::string_view::npos) ? path.substr(pos)
                                         : path.substr(pos, next - pos);
    if (seg == ".") {
      // игнорируем текущий каталог
    } else if (seg == "..") {
      if (!segments.empty()) {
        segments.pop_back();
      }
    } else {
      segments.push_back(seg);
    }
    if (next == std::string_view::npos) break;
    pos = next + 1;
  }

  bool hadTrailingSlash = false;
  if (!path.empty()) {
    if (path.back() == '/') {
      hadTrailingSlash = true;
    } else {
      size_t lastSlash = path.rfind('/');
      std::string_view lastSeg =
          (lastSlash == std::string_view::npos) ? path : path.substr(lastSlash + 1);
      if (lastSeg == "." || lastSeg == "..") {
        hadTrailingSlash = true;
      }
    }
  }

  std::string out;
  out.reserve(path.size() + 2);
  for (size_t i = 0; i < segments.size(); ++i) {
    out.push_back('/');
    out.append(segments[i]);
  }
  if (out.empty()) {
    return "/";
  }
  if (hadTrailingSlash && out.back() != '/') {
    out.push_back('/');
  }
  return out;
}

struct ParsedUrl {
  std::string scheme;   // в нижнем регистре
  std::string host;     // нормализованный (включая IPv4 -> a.b.c.d)
  std::string path;     // всегда начинается с '/'
  std::string query;    // без '?', пусто если query отсутствует
  bool hasQuery{false};
  bool isIp{false};
};

std::optional<ParsedUrl> ParseAndCanonicalize(std::string_view rawUrl) {
  // 1. Удаляем ASCII tab, CR, LF (0x09, 0x0D, 0x0A)
  std::string cleaned;
  cleaned.reserve(rawUrl.size());
  for (char c : rawUrl) {
    if (c == '\t' || c == '\r' || c == '\n') continue;
    cleaned.push_back(c);
  }

  // 2. Обрезаем пробелы/ASCII-управляющие по краям
  cleaned = TrimHttpWs(cleaned);
  if (cleaned.empty()) return std::nullopt;

  // 3. Отсекаем #fragment
  size_t hashPos = cleaned.find('#');
  if (hashPos != std::string::npos) {
    cleaned.erase(hashPos);
  }

  // 4. Циклическое percent-декодирование до стабилизации
  std::string url = PercentDecodeFully(cleaned);
  url = TrimHttpWs(url);
  if (url.empty()) return std::nullopt;

  // 5. Выделяем схему
  std::string scheme = "http";
  std::string_view rest(url);
  size_t schemeSep = url.find("://");
  if (schemeSep != std::string::npos) {
    std::string candidate = ToLowerAscii(std::string_view(url).substr(0, schemeSep));
    bool validScheme = !candidate.empty();
    for (size_t i = 0; validScheme && i < candidate.size(); ++i) {
      char c = candidate[i];
      bool ok = (i == 0) ? (c >= 'a' && c <= 'z')
                         : ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
                            c == '+' || c == '-' || c == '.');
      if (!ok) validScheme = false;
    }
    if (validScheme) {
      scheme = std::move(candidate);
      rest = std::string_view(url).substr(schemeSep + 3);
    }
  } else if (url.size() >= 5 && url.compare(0, 5, "http:") == 0) {
    scheme = "http";
    rest = std::string_view(url).substr(5);
    while (!rest.empty() && rest.front() == '/') rest.remove_prefix(1);
  } else if (url.size() >= 6 && url.compare(0, 6, "https:") == 0) {
    scheme = "https";
    rest = std::string_view(url).substr(6);
    while (!rest.empty() && rest.front() == '/') rest.remove_prefix(1);
  }

  size_t authEnd = rest.find_first_of("/?");
  std::string_view authority =
      (authEnd == std::string_view::npos) ? rest : rest.substr(0, authEnd);
  std::string_view afterAuthority =
      (authEnd == std::string_view::npos) ? std::string_view() : rest.substr(authEnd);

  // Удаляем userinfo@
  if (auto atPos = authority.rfind('@'); atPos != std::string_view::npos) {
    authority = authority.substr(atPos + 1);
  }

  // Разделяем хост и порт (IPv6 в квадратных скобках); порт отбрасывается по спецификации.
  std::string_view hostView = authority;
  if (!authority.empty() && authority.front() == '[') {
    size_t close = authority.find(']');
    if (close != std::string_view::npos) {
      hostView = authority.substr(0, close + 1);
    }
  } else {
    size_t colon = authority.rfind(':');
    if (colon != std::string_view::npos) {
      hostView = authority.substr(0, colon);
    }
  }

  ParsedUrl result;
  result.scheme = std::move(scheme);
  bool isIp = false;
  result.host = NormalizeHost(hostView, isIp);
  result.isIp = isIp;
  if (result.host.empty()) return std::nullopt;

  std::string_view pathAndQuery = afterAuthority;
  size_t qPos = pathAndQuery.find('?');
  std::string_view rawPath;
  if (qPos != std::string_view::npos) {
    rawPath = pathAndQuery.substr(0, qPos);
    result.query = std::string(pathAndQuery.substr(qPos + 1));
    result.hasQuery = true;
  } else {
    rawPath = pathAndQuery;
  }

  // Схлопываем последовательные '/' в пути
  std::string collapsedPath;
  collapsedPath.reserve(rawPath.size());
  for (char c : rawPath) {
    if (c == '/' && !collapsedPath.empty() && collapsedPath.back() == '/') {
      continue;
    }
    collapsedPath.push_back(c);
  }

  if (collapsedPath.empty()) {
    result.path = "/";
  } else {
    if (collapsedPath.front() != '/') {
      collapsedPath.insert(collapsedPath.begin(), '/');
    }
    result.path = ResolveUrlPath(collapsedPath);
  }

  return result;
}

std::array<uint8_t, 32> HashCanonical(std::string_view canonicalUrl) {
  auto digest = security::crypto::Digest(security::crypto::HashAlgorithm::Sha256,
                                         canonicalUrl);
  std::array<uint8_t, 32> out{};
  if (digest.size() == 32) {
    std::memcpy(out.data(), digest.data(), 32);
  }
  return out;
}

void InsertSortedUnique(std::vector<uint32_t>& vec, uint32_t val) {
  auto it = std::lower_bound(vec.begin(), vec.end(), val);
  if (it == vec.end() || *it != val) {
    vec.insert(it, val);
  }
}

void InsertSortedUniqueHash(std::vector<std::array<uint8_t, 32>>& vec,
                            const std::array<uint8_t, 32>& h) {
  auto it = std::lower_bound(vec.begin(), vec.end(), h);
  if (it == vec.end() || *it != h) {
    vec.insert(it, h);
  }
}

}  // namespace

std::string_view ThreatListName(ThreatList list) noexcept {
  switch (list) {
    case ThreatList::None: return "";
    case ThreatList::Phishing: return "goog-phish-proto";
    case ThreatList::Malware: return "goog-malware-proto";
    case ThreatList::UnwantedSoftware: return "goog-unwanted-proto";
    case ThreatList::HarmfulApplication: return "goog-harmful-proto";
  }
  return "";
}

std::string CanonicalizeUrl(std::string_view rawUrl) {
  auto parsed = ParseAndCanonicalize(rawUrl);
  if (!parsed.has_value()) {
    return "";
  }

  std::string pathEsc = PercentEscapeCanonical(parsed->path);
  std::string queryEsc =
      parsed->hasQuery ? PercentEscapeCanonical(parsed->query) : std::string();

  std::string out;
  out.reserve(parsed->scheme.size() + 3 + parsed->host.size() + pathEsc.size() +
              queryEsc.size() + 8);
  out.append(parsed->scheme);
  out.append("://");
  out.append(parsed->host);
  out.append(pathEsc);
  if (parsed->hasQuery) {
    out.push_back('?');
    out.append(queryEsc);
  }
  return out;
}

std::vector<std::string> GenerateHostPathExpressions(std::string_view rawUrl) {
  std::vector<std::string> exprs;
  auto parsed = ParseAndCanonicalize(rawUrl);
  if (!parsed.has_value() || parsed->host.empty()) {
    return exprs;
  }

  const std::string& host = parsed->host;
  const std::string pathEsc = PercentEscapeCanonical(parsed->path);
  const std::string queryEsc =
      parsed->hasQuery ? PercentEscapeCanonical(parsed->query) : std::string();

  // Варианты пути: полный путь с query, полный путь без query, "/", и до 4 префиксов пути по '/'.
  std::vector<std::string> pathVariants;
  if (parsed->hasQuery) {
    std::string fullWithQuery = pathEsc + "?" + queryEsc;
    pathVariants.push_back(std::move(fullWithQuery));
  }
  pathVariants.push_back(pathEsc);
  pathVariants.push_back("/");

  size_t addedPrefixes = 0;
  for (size_t slash = pathEsc.find('/', 1);
       slash != std::string::npos && addedPrefixes < 4;
       slash = pathEsc.find('/', slash + 1)) {
    std::string prefix = pathEsc.substr(0, slash + 1);
    if (prefix != pathEsc) {
      pathVariants.push_back(std::move(prefix));
      ++addedPrefixes;
    }
  }

  // Варианты хоста: сам хост + до 4 суффиксов из последних 5 компонентов кроме TLD.
  std::vector<std::string> hostVariants;
  if (parsed->isIp || host.front() == '[') {
    hostVariants.push_back(host);
  } else {
    hostVariants.push_back(host);
    std::vector<size_t> dotPositions;
    for (size_t i = 0; i < host.size(); ++i) {
      if (host[i] == '.') dotPositions.push_back(i);
    }
    const size_t numLabels = dotPositions.size() + 1;
    const size_t maxLen = std::min<size_t>(numLabels, 5);
    // Длина суффикса k от maxLen вниз до 2 (компонент длины 1 — TLD — исключается)
    for (size_t k = maxLen; k >= 2; --k) {
      if (k == numLabels) continue;  // сам хост уже добавлен
      const size_t startLabel = numLabels - k;
      const size_t dotIdx = startLabel - 1;
      if (dotIdx < dotPositions.size()) {
        hostVariants.push_back(host.substr(dotPositions[dotIdx] + 1));
      }
    }
  }

  auto addUnique = [&exprs](std::string expr) {
    if (exprs.size() >= 30 || expr.empty()) return;
    for (const auto& existing : exprs) {
      if (existing == expr) return;
    }
    exprs.push_back(std::move(expr));
  };

  for (const auto& h : hostVariants) {
    for (const auto& p : pathVariants) {
      if (exprs.size() >= 30) return exprs;
      addUnique(h + p);
    }
  }

  return exprs;
}

std::array<uint8_t, 32> HashExpressionSha256(std::string_view expr) {
  return HashCanonical(expr);
}

uint32_t HashPrefix4(const std::array<uint8_t, 32>& fullHash) noexcept {
  return (static_cast<uint32_t>(fullHash[0]) << 24) |
         (static_cast<uint32_t>(fullHash[1]) << 16) |
         (static_cast<uint32_t>(fullHash[2]) << 8) |
         static_cast<uint32_t>(fullHash[3]);
}

std::vector<uint32_t> DecodeRiceGolombDeltas(const uint8_t* data,
                                             size_t len,
                                             uint32_t firstValue,
                                             uint8_t riceParameter,
                                             size_t numEntries) {
  std::vector<uint32_t> result;
  // Защита от некорректных параметров и переполнений
  if (numEntries == 0 || numEntries > 1000000 || riceParameter > 28) {
    return result;
  }
  result.reserve(numEntries);
  result.push_back(firstValue);

  if (numEntries == 1 || !data || len == 0 ||
      len > std::numeric_limits<size_t>::max() / 8) {
    return result;
  }

  const size_t totalBits = len * 8;
  size_t bitPos = 0;

  for (size_t i = 1; i < numEntries; ++i) {
    // Читаем унарную часть q (число единиц до 0-бита, LSB-first)
    uint64_t q = 0;
    while (true) {
      if (bitPos >= totalBits) {
        return result;
      }
      uint8_t bit = (data[bitPos >> 3] >> (bitPos & 7)) & 1U;
      ++bitPos;
      if (bit == 0) break;
      ++q;
      if (q > 0xFFFFFFFFULL) {
        return result;
      }
    }

    // Читаем riceParameter младших бит остатка r (LSB-first)
    uint64_t r = 0;
    for (uint8_t b = 0; b < riceParameter; ++b) {
      if (bitPos >= totalBits) {
        return result;
      }
      uint8_t bit = (data[bitPos >> 3] >> (bitPos & 7)) & 1U;
      ++bitPos;
      r |= (static_cast<uint64_t>(bit) << b);
    }

    const uint64_t delta = (q << riceParameter) | r;
    const uint64_t nextVal = static_cast<uint64_t>(result.back()) + delta;
    if (nextVal > std::numeric_limits<uint32_t>::max()) {
      return result;
    }
    result.push_back(static_cast<uint32_t>(nextVal));
  }

  return result;
}

std::vector<uint8_t> EncodeRiceGolombDeltas(
    const std::vector<uint32_t>& sortedValues,
    uint8_t riceParameter) {
  std::vector<uint8_t> out;
  if (sortedValues.empty() || riceParameter > 28) {
    return out;
  }

  std::vector<uint8_t> bits;
  bits.reserve(sortedValues.size() * 8);

  auto pushBit = [&bits](uint8_t b) { bits.push_back(b & 1U); };

  for (size_t i = 1; i < sortedValues.size(); ++i) {
    uint32_t delta =
        (sortedValues[i] > sortedValues[i - 1])
            ? (sortedValues[i] - sortedValues[i - 1])
            : 0U;
    uint64_t q = static_cast<uint64_t>(delta) >> riceParameter;
    uint64_t r = static_cast<uint64_t>(delta) & ((1ULL << riceParameter) - 1ULL);

    // Унарный код q: q единиц, затем 0
    for (uint64_t j = 0; j < q; ++j) {
      pushBit(1);
    }
    pushBit(0);

    // riceParameter младших бит остатка r (LSB-first)
    for (uint8_t b = 0; b < riceParameter; ++b) {
      pushBit(static_cast<uint8_t>((r >> b) & 1U));
    }
  }

  // Упаковываем биты в байты LSB-first
  out.assign((bits.size() + 7) / 8, 0);
  for (size_t i = 0; i < bits.size(); ++i) {
    if (bits[i] != 0) {
      out[i >> 3] |= static_cast<uint8_t>(1U << (i & 7));
    }
  }
  return out;
}

UrlClassifierService::UrlClassifierService() {
  // Встроенные тестовые URL апстрим Firefox Safe Browsing
  addThreatUrl(ThreatList::Phishing,
               "http://testsafebrowsing.appspot.com/s/phishing.html");
  addThreatUrl(ThreatList::Phishing,
               "https://testsafebrowsing.appspot.com/s/phishing.html");
  addThreatUrl(ThreatList::Phishing,
               "http://itisatrap.org/firefox/its-a-trap.html");

  addThreatUrl(ThreatList::Malware,
               "http://testsafebrowsing.appspot.com/s/malware.html");
  addThreatUrl(ThreatList::Malware,
               "http://itisatrap.org/firefox/its-an-attack.html");

  addThreatUrl(ThreatList::UnwantedSoftware,
               "http://testsafebrowsing.appspot.com/s/unwanted.html");
}

UrlClassifierService::ListStorage* UrlClassifierService::storageFor(
    ThreatList list) noexcept {
  switch (list) {
    case ThreatList::Phishing: return &mPhishing;
    case ThreatList::Malware: return &mMalware;
    case ThreatList::UnwantedSoftware: return &mUnwanted;
    case ThreatList::HarmfulApplication: return &mHarmful;
    case ThreatList::None: return nullptr;
  }
  return nullptr;
}

const UrlClassifierService::ListStorage* UrlClassifierService::storageFor(
    ThreatList list) const noexcept {
  switch (list) {
    case ThreatList::Phishing: return &mPhishing;
    case ThreatList::Malware: return &mMalware;
    case ThreatList::UnwantedSoftware: return &mUnwanted;
    case ThreatList::HarmfulApplication: return &mHarmful;
    case ThreatList::None: return nullptr;
  }
  return nullptr;
}

bool UrlClassifierService::isListAllowed(ThreatList list) const noexcept {
  if (!enabled) return false;
  switch (list) {
    case ThreatList::Phishing: return phishingEnabled;
    case ThreatList::Malware: return malwareEnabled;
    case ThreatList::UnwantedSoftware: return unwantedEnabled;
    case ThreatList::HarmfulApplication: return true;
    case ThreatList::None: return false;
  }
  return false;
}

void UrlClassifierService::addThreatUrl(ThreatList list, std::string_view url) {
  ListStorage* st = storageFor(list);
  if (!st) return;
  auto exprs = GenerateHostPathExpressions(url);
  std::string keyExpr = !exprs.empty() ? exprs.front() : CanonicalizeUrl(url);
  if (keyExpr.empty()) return;
  std::array<uint8_t, 32> h = HashCanonical(keyExpr);
  uint32_t prefix = HashPrefix4(h);
  InsertSortedUnique(st->prefixes, prefix);
  InsertSortedUniqueHash(st->fullHashes, h);
}

void UrlClassifierService::addThreatFullHash(
    ThreatList list, const std::array<uint8_t, 32>& fullHash) {
  ListStorage* st = storageFor(list);
  if (!st) return;
  uint32_t prefix = HashPrefix4(fullHash);
  InsertSortedUnique(st->prefixes, prefix);
  InsertSortedUniqueHash(st->fullHashes, fullHash);
}

size_t UrlClassifierService::loadRiceEncodedPrefixes(ThreatList list,
                                                     const uint8_t* data,
                                                     size_t len,
                                                     uint32_t firstValue,
                                                     uint8_t riceParameter,
                                                     size_t numEntries) {
  ListStorage* st = storageFor(list);
  if (!st || numEntries == 0 || numEntries > 1000000 || riceParameter > 28) {
    return 0;
  }
  std::vector<uint32_t> decoded = DecodeRiceGolombDeltas(
      data, len, firstValue, riceParameter, numEntries);
  if (decoded.empty()) return 0;

  size_t added = 0;
  for (uint32_t p : decoded) {
    auto it = std::lower_bound(st->prefixes.begin(), st->prefixes.end(), p);
    if (it == st->prefixes.end() || *it != p) {
      st->prefixes.insert(it, p);
      ++added;
    }
  }
  return added;
}

bool UrlClassifierService::hasPrefixMatch(ThreatList list,
                                          uint32_t prefix4) const {
  const ListStorage* st = storageFor(list);
  if (!st || st->prefixes.empty()) return false;
  return std::binary_search(st->prefixes.begin(), st->prefixes.end(), prefix4);
}

ThreatMatch UrlClassifierService::classify(std::string_view url) const {
  ThreatMatch match;
  if (!enabled) return match;

  std::vector<std::string> exprs = GenerateHostPathExpressions(url);
  if (exprs.empty()) {
    std::string canon = CanonicalizeUrl(url);
    if (canon.empty()) return match;
    exprs.push_back(std::move(canon));
  }

  const ThreatList orderedLists[] = {
      ThreatList::Phishing,
      ThreatList::Malware,
      ThreatList::UnwantedSoftware,
      ThreatList::HarmfulApplication,
  };

  for (ThreatList list : orderedLists) {
    if (!isListAllowed(list)) continue;
    const ListStorage* st = storageFor(list);
    if (!st || st->fullHashes.empty()) continue;

    for (const std::string& expr : exprs) {
      std::array<uint8_t, 32> fullHash = HashExpressionSha256(expr);
      uint32_t prefix4 = HashPrefix4(fullHash);
      // Двухэтапная проверка: быстрый префиксный индекс + сверка полного 32-байтного хеша
      if (!hasPrefixMatch(list, prefix4)) continue;
      if (!std::binary_search(st->fullHashes.begin(), st->fullHashes.end(),
                              fullHash)) {
        continue;
      }
      match.matched = true;
      match.list = list;
      match.listName = std::string(ThreatListName(list));
      match.matchedExpression = expr;
      match.hashHex = security::crypto::HexEncode(fullHash.data(), fullHash.size());
      return match;
    }
  }

  return match;
}

size_t UrlClassifierService::entryCount(ThreatList list) const noexcept {
  const ListStorage* st = storageFor(list);
  return st ? st->fullHashes.size() : 0;
}

std::string UrlClassifierService::serializeDatabase() const {
  std::string out;
  out.reserve(256);

  out += "FFSB1\n";
  out += "flags=";
  out += std::to_string(enabled ? 1 : 0);
  out.push_back(',');
  out += std::to_string(phishingEnabled ? 1 : 0);
  out.push_back(',');
  out += std::to_string(malwareEnabled ? 1 : 0);
  out.push_back(',');
  out += std::to_string(unwantedEnabled ? 1 : 0);
  out.push_back('\n');

  const std::pair<ThreatList, const ListStorage*> lists[] = {
      {ThreatList::Phishing, &mPhishing},
      {ThreatList::Malware, &mMalware},
      {ThreatList::UnwantedSoftware, &mUnwanted},
      {ThreatList::HarmfulApplication, &mHarmful},
  };

  for (const auto& [list, st] : lists) {
    out += "list ";
    out += ThreatListName(list);
    out.push_back('\n');

    for (const auto& h : st->fullHashes) {
      out += "h ";
      out += security::crypto::HexEncode(h.data(), h.size());
      out.push_back('\n');
    }
    for (uint32_t p : st->prefixes) {
      uint8_t be[4] = {
          static_cast<uint8_t>((p >> 24) & 0xFFU),
          static_cast<uint8_t>((p >> 16) & 0xFFU),
          static_cast<uint8_t>((p >> 8) & 0xFFU),
          static_cast<uint8_t>(p & 0xFFU),
      };
      out += "p ";
      out += security::crypto::HexEncode(be, 4);
      out.push_back('\n');
    }
  }

  return out;
}

size_t UrlClassifierService::deserializeDatabase(std::string_view data) {
  mPhishing = {};
  mMalware = {};
  mUnwanted = {};
  mHarmful = {};

  if (data.empty()) {
    enabled = true;
    phishingEnabled = true;
    malwareEnabled = true;
    unwantedEnabled = true;
    return 0;
  }

  size_t pos = 0;
  auto nextLine = [&data, &pos]() -> std::string_view {
    if (pos >= data.size()) return {};
    size_t nl = data.find('\n', pos);
    std::string_view line =
        (nl == std::string_view::npos) ? data.substr(pos)
                                       : data.substr(pos, nl - pos);
    pos = (nl == std::string_view::npos) ? data.size() : nl + 1;
    return line;
  };

  std::string_view header = nextLine();
  if (header != "FFSB1") {
    enabled = true;
    phishingEnabled = true;
    malwareEnabled = true;
    unwantedEnabled = true;
    return 0;
  }

  std::string_view flagsLine = nextLine();
  if (flagsLine.rfind("flags=", 0) == 0) {
    std::string_view vals = flagsLine.substr(6);
    int parsed[4] = {1, 1, 1, 1};
    size_t idx = 0;
    size_t offset = 0;
    while (idx < 4 && offset < vals.size()) {
      size_t comma = vals.find(',', offset);
      std::string_view tok =
          (comma == std::string_view::npos) ? vals.substr(offset)
                                            : vals.substr(offset, comma - offset);
      parsed[idx++] = (tok == "1") ? 1 : 0;
      if (comma == std::string_view::npos) break;
      offset = comma + 1;
    }
    enabled = parsed[0] != 0;
    phishingEnabled = parsed[1] != 0;
    malwareEnabled = parsed[2] != 0;
    unwantedEnabled = parsed[3] != 0;
  }

  auto parseListName = [](std::string_view name) -> ThreatList {
    if (name == "goog-phish-proto") return ThreatList::Phishing;
    if (name == "goog-malware-proto") return ThreatList::Malware;
    if (name == "goog-unwanted-proto") return ThreatList::UnwantedSoftware;
    if (name == "goog-harmful-proto") return ThreatList::HarmfulApplication;
    return ThreatList::None;
  };

  ThreatList currentList = ThreatList::None;
  size_t loadedHashes = 0;

  while (pos < data.size()) {
    std::string_view line = nextLine();
    if (line.empty()) continue;

    if (line.rfind("list ", 0) == 0) {
      currentList = parseListName(line.substr(5));
      continue;
    }

    if (currentList == ThreatList::None) continue;

    if (line.rfind("p ", 0) == 0 && line.size() == 10) {
      uint64_t pval = 0;
      if (ParseDigitsBase(line.substr(2, 8), 16, pval) && pval <= 0xFFFFFFFFULL) {
        ListStorage* st = storageFor(currentList);
        if (st) InsertSortedUnique(st->prefixes, static_cast<uint32_t>(pval));
      }
      continue;
    }

    if (line.rfind("h ", 0) == 0 && line.size() == 66) {
      std::string_view hex = line.substr(2, 64);
      std::array<uint8_t, 32> h{};
      bool ok = true;
      for (size_t i = 0; i < 32; ++i) {
        int hi = HexNibble(static_cast<unsigned char>(hex[i * 2]));
        int lo = HexNibble(static_cast<unsigned char>(hex[i * 2 + 1]));
        if (hi < 0 || lo < 0) {
          ok = false;
          break;
        }
        h[i] = static_cast<uint8_t>((hi << 4) | lo);
      }
      if (ok) {
        ListStorage* st = storageFor(currentList);
        if (st) {
          InsertSortedUniqueHash(st->fullHashes, h);
          InsertSortedUnique(st->prefixes, HashPrefix4(h));
          ++loadedHashes;
        }
      }
    }
  }

  return loadedHashes;
}

}  // namespace security::safebrowsing
