/* MPL 2.0 - network/cache
 *
 * Реализация HTTP-кэша RFC 9111 / Gecko netwerk/cache2.
 */
#include "network/cache/http_cache.hpp"

#include <algorithm>
#include <cctype>
#include <utility>

namespace network::cache {

namespace {

std::string_view Trim(std::string_view s) noexcept {
  while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) {
    s.remove_prefix(1);
  }
  while (!s.empty() && (s.back() == ' ' || s.back() == '\t')) {
    s.remove_suffix(1);
  }
  return s;
}

bool EqualsIgnoreCase(std::string_view a, std::string_view b) noexcept {
  if (a.size() != b.size()) return false;
  for (size_t i = 0; i < a.size(); ++i) {
    if (std::tolower(static_cast<unsigned char>(a[i])) !=
        std::tolower(static_cast<unsigned char>(b[i]))) {
      return false;
    }
  }
  return true;
}

std::string ToLower(std::string_view s) {
  std::string out;
  out.reserve(s.size());
  for (unsigned char c : s) {
    out.push_back(static_cast<char>(std::tolower(c)));
  }
  return out;
}

std::optional<int64_t> ParseNonNegativeInt(std::string_view s) noexcept {
  s = Trim(s);
  if (s.empty()) return std::nullopt;
  if (s.size() >= 2 && s.front() == '"' && s.back() == '"') {
    s = s.substr(1, s.size() - 2);
  }
  if (s.empty()) return std::nullopt;
  int64_t val = 0;
  for (unsigned char c : s) {
    if (!std::isdigit(c)) return std::nullopt;
    if (val > 100000000000LL) return 100000000000LL;
    val = val * 10 + (c - '0');
  }
  return val;
}

int64_t DaysFromCivil(int64_t y, unsigned m, unsigned d) noexcept {
  y -= (m <= 2) ? 1 : 0;
  const int64_t era = (y >= 0 ? y : y - 399) / 400;
  const uint64_t yoe = static_cast<uint64_t>(y - era * 400);
  const uint64_t doy =
      (153ULL * (m + (m > 2 ? static_cast<unsigned>(-3) : 9U)) + 2ULL) / 5ULL +
      d - 1ULL;
  const uint64_t doe = yoe * 365ULL + yoe / 4ULL - yoe / 100ULL + doy;
  return era * 146097LL + static_cast<int64_t>(doe) - 719468LL;
}

int ParseMonth3(std::string_view m) noexcept {
  if (m.size() != 3) return 0;
  if (EqualsIgnoreCase(m, "jan")) return 1;
  if (EqualsIgnoreCase(m, "feb")) return 2;
  if (EqualsIgnoreCase(m, "mar")) return 3;
  if (EqualsIgnoreCase(m, "apr")) return 4;
  if (EqualsIgnoreCase(m, "may")) return 5;
  if (EqualsIgnoreCase(m, "jun")) return 6;
  if (EqualsIgnoreCase(m, "jul")) return 7;
  if (EqualsIgnoreCase(m, "aug")) return 8;
  if (EqualsIgnoreCase(m, "sep")) return 9;
  if (EqualsIgnoreCase(m, "oct")) return 10;
  if (EqualsIgnoreCase(m, "nov")) return 11;
  if (EqualsIgnoreCase(m, "dec")) return 12;
  return 0;
}

bool ParseHms(std::string_view s, int& h, int& m, int& sec) noexcept {
  if (s.size() != 8 || s[2] != ':' || s[5] != ':') return false;
  auto d2 = [&](size_t off, int& out) -> bool {
    if (!std::isdigit(static_cast<unsigned char>(s[off])) ||
        !std::isdigit(static_cast<unsigned char>(s[off + 1]))) {
      return false;
    }
    out = (s[off] - '0') * 10 + (s[off + 1] - '0');
    return true;
  };
  return d2(0, h) && d2(3, m) && d2(6, sec) && h <= 23 && m <= 59 && sec <= 59;
}

bool IsCacheableStatusByDefault(uint16_t status) noexcept {
  // RFC 9110 §15.1 heuristically cacheable status codes.
  switch (status) {
    case 200:
    case 203:
    case 204:
    case 206:
    case 300:
    case 301:
    case 404:
    case 405:
    case 410:
    case 414:
    case 501:
      return true;
    default:
      return false;
  }
}

}  // namespace

CacheControl ParseCacheControl(std::string_view header) {
  CacheControl cc;
  size_t pos = 0;
  const size_t n = header.size();
  while (pos < n) {
    // Разбор токенов с учётом кавычек (например no-cache="Set-Cookie").
    while (pos < n && (header[pos] == ' ' || header[pos] == '\t' || header[pos] == ',')) {
      ++pos;
    }
    if (pos >= n) break;
    size_t start = pos;
    bool inQuote = false;
    while (pos < n) {
      char c = header[pos];
      if (c == '"' && (pos == start || header[pos - 1] != '\\')) {
        inQuote = !inQuote;
      } else if (c == ',' && !inQuote) {
        break;
      }
      ++pos;
    }
    std::string_view token = Trim(header.substr(start, pos - start));
    if (token.empty()) continue;

    size_t eq = token.find('=');
    std::string_view key = Trim(eq == std::string_view::npos ? token : token.substr(0, eq));
    std::string_view val =
        (eq == std::string_view::npos) ? std::string_view{} : Trim(token.substr(eq + 1));

    if (EqualsIgnoreCase(key, "no-store")) {
      cc.noStore = true;
    } else if (EqualsIgnoreCase(key, "no-cache")) {
      cc.noCache = true;
    } else if (EqualsIgnoreCase(key, "must-revalidate")) {
      cc.mustRevalidate = true;
    } else if (EqualsIgnoreCase(key, "public")) {
      cc.isPublic = true;
    } else if (EqualsIgnoreCase(key, "private")) {
      cc.isPrivate = true;
    } else if (EqualsIgnoreCase(key, "immutable")) {
      cc.immutable = true;
    } else if (EqualsIgnoreCase(key, "max-age")) {
      cc.maxAge = ParseNonNegativeInt(val);
    } else if (EqualsIgnoreCase(key, "s-maxage")) {
      cc.sMaxAge = ParseNonNegativeInt(val);
    } else if (EqualsIgnoreCase(key, "stale-while-revalidate")) {
      cc.staleWhileRevalidate = ParseNonNegativeInt(val);
    } else if (EqualsIgnoreCase(key, "max-stale")) {
      cc.maxStale = ParseNonNegativeInt(val);
    } else if (EqualsIgnoreCase(key, "min-fresh")) {
      cc.minFresh = ParseNonNegativeInt(val);
    }
  }
  return cc;
}

std::optional<int64_t> ParseHttpDate(std::string_view input) noexcept {
  input = Trim(input);
  if (input.empty()) return std::nullopt;

  // Разбиение на пробельные токены.
  std::vector<std::string_view> toks;
  size_t pos = 0;
  while (pos < input.size()) {
    while (pos < input.size() && (input[pos] == ' ' || input[pos] == '\t')) ++pos;
    if (pos >= input.size()) break;
    size_t start = pos;
    while (pos < input.size() && input[pos] != ' ' && input[pos] != '\t') ++pos;
    toks.push_back(input.substr(start, pos - start));
  }

  int day = 0, mon = 0, year = 0, hour = 0, min = 0, sec = 0;

  // Формат 1 (IMF-fixdate): "Sun, 06 Nov 1994 08:49:37 GMT"
  if (toks.size() >= 5 && toks[0].back() == ',' && toks[1].find('-') == std::string_view::npos) {
    auto d = ParseNonNegativeInt(toks[1]);
    mon = ParseMonth3(toks[2]);
    auto y = ParseNonNegativeInt(toks[3]);
    if (!d || mon == 0 || !y || !ParseHms(toks[4], hour, min, sec)) {
      return std::nullopt;
    }
    day = static_cast<int>(*d);
    year = static_cast<int>(*y);
  }
  // Формат 2 (RFC 850): "Sunday, 06-Nov-94 08:49:37 GMT"
  else if (toks.size() >= 3 && toks[1].find('-') != std::string_view::npos) {
    std::string_view dm = toks[1];
    size_t d1 = dm.find('-');
    size_t d2 = (d1 == std::string_view::npos) ? std::string_view::npos : dm.find('-', d1 + 1);
    if (d1 == std::string_view::npos || d2 == std::string_view::npos) {
      return std::nullopt;
    }
    auto d = ParseNonNegativeInt(dm.substr(0, d1));
    mon = ParseMonth3(dm.substr(d1 + 1, d2 - d1 - 1));
    auto y = ParseNonNegativeInt(dm.substr(d2 + 1));
    if (!d || mon == 0 || !y || !ParseHms(toks[2], hour, min, sec)) {
      return std::nullopt;
    }
    day = static_cast<int>(*d);
    year = static_cast<int>(*y);
    if (year < 70) year += 2000;
    else if (year < 100) year += 1900;
  }
  // Формат 3 (asctime): "Sun Nov  6 08:49:37 1994"
  else if (toks.size() == 5) {
    mon = ParseMonth3(toks[1]);
    auto d = ParseNonNegativeInt(toks[2]);
    auto y = ParseNonNegativeInt(toks[4]);
    if (mon == 0 || !d || !y || !ParseHms(toks[3], hour, min, sec)) {
      return std::nullopt;
    }
    day = static_cast<int>(*d);
    year = static_cast<int>(*y);
  } else {
    return std::nullopt;
  }

  if (year < 1970 || day < 1 || day > 31) return std::nullopt;
  int64_t days = DaysFromCivil(year, static_cast<unsigned>(mon), static_cast<unsigned>(day));
  return days * 86400LL + hour * 3600LL + min * 60LL + sec;
}

//-----------------------------------------------------------------------------
// HttpCacheStorage
//-----------------------------------------------------------------------------

HttpCacheStorage::HttpCacheStorage(size_t maxCapacityBytes)
    : mMaxCapacityBytes(maxCapacityBytes) {}

std::optional<std::string> HttpCacheStorage::FindHeader(
    const HeaderList& headers, std::string_view name) {
  std::string combined;
  bool found = false;
  for (const auto& [k, v] : headers) {
    if (EqualsIgnoreCase(k, name)) {
      if (found) combined.append(", ");
      combined.append(v);
      found = true;
    }
  }
  if (!found) return std::nullopt;
  return combined;
}

int64_t HttpCacheStorage::ComputeFreshness(const CacheControl& cc,
                                           const HeaderList& responseHeaders,
                                           int64_t nowSec,
                                           int64_t& outDateSec) {
  auto dateHdr = FindHeader(responseHeaders, "Date");
  auto parsedDate = dateHdr ? ParseHttpDate(*dateHdr) : std::nullopt;
  outDateSec = parsedDate.value_or(nowSec);

  // Приоритет 1: Cache-Control: max-age (RFC 9111 §4.2.1 — приватный кэш браузера).
  if (cc.maxAge.has_value()) {
    return *cc.maxAge;
  }

  // Приоритет 2: Expires - Date.
  auto expiresHdr = FindHeader(responseHeaders, "Expires");
  if (expiresHdr.has_value()) {
    auto expTime = ParseHttpDate(*expiresHdr);
    if (!expTime.has_value()) {
      return 0;  // Невалидный Expires (например "0") означает уже устарело.
    }
    int64_t diff = *expTime - outDateSec;
    return diff > 0 ? diff : 0;
  }

  // Приоритет 3: эвристика 10% от (Date - Last-Modified) (RFC 9111 §4.2.2).
  auto lmHdr = FindHeader(responseHeaders, "Last-Modified");
  if (lmHdr.has_value()) {
    auto lmTime = ParseHttpDate(*lmHdr);
    if (lmTime.has_value() && outDateSec > *lmTime) {
      return (outDateSec - *lmTime) / 10;
    }
  }

  return 0;
}

bool HttpCacheStorage::VaryMatches(const CacheEntry& entry,
                                   const HeaderList& requestHeaders) {
  if (entry.varyStar) {
    return false;  // RFC 9111 §4.1: Vary: * никогда не совпадает.
  }
  for (const auto& field : entry.varyHeaders) {
    auto storedVal = FindHeader(entry.storedRequestHeaders, field);
    auto currentVal = FindHeader(requestHeaders, field);
    if (storedVal != currentVal) {
      return false;
    }
  }
  return true;
}

bool HttpCacheStorage::Store(std::string_view url, uint16_t statusCode,
                             const HeaderList& requestHeaders,
                             const HeaderList& responseHeaders,
                             std::string body, int64_t nowSec) {
  if (url.empty()) return false;

  auto ccHdr = FindHeader(responseHeaders, "Cache-Control");
  CacheControl cc = ccHdr ? ParseCacheControl(*ccHdr) : CacheControl{};
  if (cc.noStore) {
    return false;
  }

  // Проверка допустимости кэширования статуса.
  bool explicitLifetime = cc.maxAge.has_value() || cc.isPublic || cc.isPrivate ||
                          FindHeader(responseHeaders, "Expires").has_value();
  if (!IsCacheableStatusByDefault(statusCode) && !explicitLifetime) {
    return false;
  }

  CacheEntry entry;
  entry.url.assign(url);
  entry.statusCode = statusCode;
  entry.responseHeaders = responseHeaders;
  entry.body = std::move(body);
  entry.storedAtSec = nowSec;
  entry.cacheControl = cc;
  entry.lastUsedSeq = ++mSeq;

  if (auto etag = FindHeader(responseHeaders, "ETag")) {
    entry.etag = std::move(*etag);
  }
  if (auto lm = FindHeader(responseHeaders, "Last-Modified")) {
    entry.lastModified = std::move(*lm);
  }

  // Разбор заголовка Vary и сохранение соответствующих заголовков запроса.
  if (auto vary = FindHeader(responseHeaders, "Vary")) {
    size_t pos = 0;
    while (pos < vary->size()) {
      size_t comma = vary->find(',', pos);
      std::string_view field = Trim(comma == std::string_view::npos
                                        ? std::string_view(*vary).substr(pos)
                                        : std::string_view(*vary).substr(pos, comma - pos));
      if (field == "*") {
        entry.varyStar = true;
        break;
      }
      if (!field.empty()) {
        std::string lowerField = ToLower(field);
        entry.varyHeaders.push_back(lowerField);
        if (auto reqVal = FindHeader(requestHeaders, lowerField)) {
          entry.storedRequestHeaders.emplace_back(lowerField, *reqVal);
        }
      }
      if (comma == std::string_view::npos) break;
      pos = comma + 1;
    }
  }

  entry.freshnessLifetimeSec =
      ComputeFreshness(cc, responseHeaders, nowSec, entry.responseDateSec);

  size_t newBytes = entry.ApproxBytes();
  if (newBytes > mMaxCapacityBytes) {
    return false;
  }

  std::string key(url);
  auto existing = mEntries.find(key);
  if (existing != mEntries.end()) {
    mCurrentBytes -= existing->second.ApproxBytes();
    mEntries.erase(existing);
  }

  mCurrentBytes += newBytes;
  mEntries.emplace(std::move(key), std::move(entry));
  EvictToCapacity();
  return true;
}

CacheLookupResult HttpCacheStorage::Lookup(std::string_view url,
                                           const HeaderList& requestHeaders,
                                           int64_t nowSec) {
  CacheLookupResult res;
  auto it = mEntries.find(std::string(url));
  if (it == mEntries.end()) {
    return res;
  }

  CacheEntry& entry = it->second;
  if (!VaryMatches(entry, requestHeaders)) {
    return res;
  }

  entry.lastUsedSeq = ++mSeq;

  // Учёт Cache-Control клиентского запроса.
  auto reqCcHdr = FindHeader(requestHeaders, "Cache-Control");
  CacheControl reqCc = reqCcHdr ? ParseCacheControl(*reqCcHdr) : CacheControl{};
  if (reqCc.noStore) {
    return res;
  }

  // Оценка возраста записи (с учётом заголовка Age, если он присутствовал).
  int64_t ageOffset = 0;
  if (auto ageHdr = FindHeader(entry.responseHeaders, "Age")) {
    if (auto parsedAge = ParseNonNegativeInt(*ageHdr)) {
      ageOffset = *parsedAge;
    }
  }
  int64_t residentTime = std::max<int64_t>(0, nowSec - entry.storedAtSec);
  int64_t currentAge = ageOffset + residentTime;

  bool needsRevalidation = entry.cacheControl.noCache || reqCc.noCache;
  if (reqCc.maxAge.has_value() && currentAge >= *reqCc.maxAge) {
    needsRevalidation = true;
  }
  if (reqCc.minFresh.has_value() &&
      entry.freshnessLifetimeSec - currentAge < *reqCc.minFresh) {
    needsRevalidation = true;
  }

  bool isFresh = !needsRevalidation &&
                 (entry.cacheControl.immutable ||
                  currentAge < entry.freshnessLifetimeSec);

  res.entry = entry;
  if (isFresh) {
    res.kind = CacheLookupKind::FreshHit;
  } else {
    res.kind = CacheLookupKind::StaleNeedsValidation;
    if (!entry.etag.empty()) {
      res.conditionalHeaders.emplace_back("If-None-Match", entry.etag);
    }
    if (!entry.lastModified.empty()) {
      res.conditionalHeaders.emplace_back("If-Modified-Since", entry.lastModified);
    }
  }
  return res;
}

bool HttpCacheStorage::ApplyNotModified(std::string_view url,
                                        const HeaderList& requestHeaders,
                                        const HeaderList& responseHeaders304,
                                        int64_t nowSec) {
  auto it = mEntries.find(std::string(url));
  if (it == mEntries.end()) return false;
  CacheEntry& entry = it->second;
  if (!VaryMatches(entry, requestHeaders)) return false;

  // Обновляем заголовки из ответа 304 (RFC 9111 §3.2).
  for (const auto& [newK, newV] : responseHeaders304) {
    bool replaced = false;
    for (auto& [oldK, oldV] : entry.responseHeaders) {
      if (EqualsIgnoreCase(oldK, newK)) {
        oldV = newV;
        replaced = true;
        break;
      }
    }
    if (!replaced) {
      entry.responseHeaders.emplace_back(newK, newV);
    }
  }

  if (auto ccHdr = FindHeader(entry.responseHeaders, "Cache-Control")) {
    entry.cacheControl = ParseCacheControl(*ccHdr);
  }
  if (auto etag = FindHeader(entry.responseHeaders, "ETag")) {
    entry.etag = *etag;
  }
  if (auto lm = FindHeader(entry.responseHeaders, "Last-Modified")) {
    entry.lastModified = *lm;
  }

  entry.storedAtSec = nowSec;
  entry.freshnessLifetimeSec = ComputeFreshness(
      entry.cacheControl, entry.responseHeaders, nowSec, entry.responseDateSec);
  entry.lastUsedSeq = ++mSeq;
  return true;
}

void HttpCacheStorage::OnUnsafeMethod(std::string_view url,
                                      std::string_view method) {
  if (EqualsIgnoreCase(method, "GET") || EqualsIgnoreCase(method, "HEAD") ||
      EqualsIgnoreCase(method, "OPTIONS") || EqualsIgnoreCase(method, "TRACE")) {
    return;
  }
  auto it = mEntries.find(std::string(url));
  if (it != mEntries.end()) {
    mCurrentBytes -= it->second.ApproxBytes();
    mEntries.erase(it);
  }
}

void HttpCacheStorage::Clear() {
  mEntries.clear();
  mCurrentBytes = 0;
}

void HttpCacheStorage::EvictToCapacity() {
  while (mCurrentBytes > mMaxCapacityBytes && !mEntries.empty()) {
    auto victim = mEntries.begin();
    for (auto it = mEntries.begin(); it != mEntries.end(); ++it) {
      if (it->second.lastUsedSeq < victim->second.lastUsedSeq) {
        victim = it;
      }
    }
    mCurrentBytes -= victim->second.ApproxBytes();
    mEntries.erase(victim);
  }
}

}  // namespace network::cache
