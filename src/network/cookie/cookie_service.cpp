/* MPL 2.0 - network/cookie
 *
 * Реализация подсистемы cookies (перевод netwerk/cookie/CookieCommons.cpp,
 * CookieParser.cpp и CookieService.cpp + RFC 6265bis).
 */
#include "network/cookie/cookie_service.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <limits>
#include <sstream>
#include <utility>

namespace network::cookie {

namespace {

// Удаление пробелов и табуляций по краям (RFC 6265 WSP).
std::string_view TrimWsp(std::string_view s) noexcept {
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
    unsigned char ca = static_cast<unsigned char>(a[i]);
    unsigned char cb = static_cast<unsigned char>(b[i]);
    if (std::tolower(ca) != std::tolower(cb)) return false;
  }
  return true;
}

bool StartsWithIgnoreCase(std::string_view s, std::string_view prefix) noexcept {
  if (s.size() < prefix.size()) return false;
  return EqualsIgnoreCase(s.substr(0, prefix.size()), prefix);
}

// Преобразование календарной даты в дни от 1970-01-01 (алгоритм Howard Hinnant).
int64_t DaysFromCivil(int64_t y, unsigned m, unsigned d) noexcept {
  y -= (m <= 2) ? 1 : 0;
  const int64_t era = (y >= 0 ? y : y - 399) / 400;
  const uint64_t yoe = static_cast<uint64_t>(y - era * 400);
  const uint64_t doy = (153ULL * (m + (m > 2 ? static_cast<unsigned>(-3) : 9U)) + 2ULL) / 5ULL + d - 1ULL;
  const uint64_t doe = yoe * 365ULL + yoe / 4ULL - yoe / 100ULL + doy;
  return era * 146097LL + static_cast<int64_t>(doe) - 719468LL;
}

bool IsLeapYear(int64_t y) noexcept {
  return (y % 4 == 0 && y % 100 != 0) || (y % 400 == 0);
}

unsigned DaysInMonth(int64_t y, unsigned m) noexcept {
  static constexpr unsigned kDays[12] = {31, 28, 31, 30, 31, 30,
                                         31, 31, 30, 31, 30, 31};
  if (m < 1 || m > 12) return 0;
  if (m == 2 && IsLeapYear(y)) return 29;
  return kDays[m - 1];
}

// Разделитель даты согласно RFC 6265 §5.1.1.
bool IsCookieDateDelimiter(unsigned char c) noexcept {
  return c == 0x09 || (c >= 0x20 && c <= 0x2F) || (c >= 0x3B && c <= 0x40) ||
         (c >= 0x5B && c <= 0x60) || (c >= 0x7B && c <= 0x7E);
}

bool ParseTimeToken(std::string_view tok, int& hour, int& minute,
                    int& second) noexcept {
  // Формат: 1*2DIGIT ":" 1*2DIGIT ":" 1*2DIGIT (с допустимым хвостом не-цифр).
  size_t pos = 0;
  auto readPart = [&](int& out) -> bool {
    size_t start = pos;
    int val = 0;
    while (pos < tok.size() &&
           std::isdigit(static_cast<unsigned char>(tok[pos])) &&
           pos - start < 2) {
      val = val * 10 + (tok[pos] - '0');
      ++pos;
    }
    if (pos == start) return false;
    // Более 2 цифр подряд в одном компоненте времени недопустимо.
    if (pos < tok.size() &&
        std::isdigit(static_cast<unsigned char>(tok[pos]))) {
      return false;
    }
    out = val;
    return true;
  };
  if (!readPart(hour)) return false;
  if (pos >= tok.size() || tok[pos] != ':') return false;
  ++pos;
  if (!readPart(minute)) return false;
  if (pos >= tok.size() || tok[pos] != ':') return false;
  ++pos;
  if (!readPart(second)) return false;
  return true;
}

bool ParseLeadingDigits(std::string_view tok, size_t minDigits, size_t maxDigits,
                        int& out) noexcept {
  size_t i = 0;
  int val = 0;
  while (i < tok.size() && std::isdigit(static_cast<unsigned char>(tok[i]))) {
    if (i >= maxDigits) return false;
    val = val * 10 + (tok[i] - '0');
    ++i;
  }
  if (i < minDigits) return false;
  out = val;
  return true;
}

int ParseMonthName(std::string_view tok) noexcept {
  if (tok.size() < 3) return 0;
  std::string_view p = tok.substr(0, 3);
  if (EqualsIgnoreCase(p, "jan")) return 1;
  if (EqualsIgnoreCase(p, "feb")) return 2;
  if (EqualsIgnoreCase(p, "mar")) return 3;
  if (EqualsIgnoreCase(p, "apr")) return 4;
  if (EqualsIgnoreCase(p, "may")) return 5;
  if (EqualsIgnoreCase(p, "jun")) return 6;
  if (EqualsIgnoreCase(p, "jul")) return 7;
  if (EqualsIgnoreCase(p, "aug")) return 8;
  if (EqualsIgnoreCase(p, "sep")) return 9;
  if (EqualsIgnoreCase(p, "oct")) return 10;
  if (EqualsIgnoreCase(p, "nov")) return 11;
  if (EqualsIgnoreCase(p, "dec")) return 12;
  return 0;
}

// Запрещённые управляющие символы в имени/значении cookie (RFC 6265bis).
bool HasInvalidControlChars(std::string_view s) noexcept {
  for (unsigned char c : s) {
    if ((c <= 0x08) || (c >= 0x0A && c <= 0x1F) || c == 0x7F) {
      return true;
    }
  }
  return false;
}

}  // namespace

//-----------------------------------------------------------------------------
// Вспомогательные функции CookieCommons
//-----------------------------------------------------------------------------

bool DomainMatches(const Cookie& cookie, std::string_view requestHost) noexcept {
  // Точный аналог CookieCommons::DomainMatches в Gecko:
  // 1) точное совпадение RawHost() == requestHost;
  // 2) для domain-cookie (host начинается с '.') — суффиксное совпадение.
  std::string_view raw = cookie.RawHost();
  if (EqualsIgnoreCase(raw, requestHost)) {
    return true;
  }
  if (cookie.isDomain && !cookie.host.empty()) {
    if (requestHost.size() > cookie.host.size()) {
      std::string_view tail =
          requestHost.substr(requestHost.size() - cookie.host.size());
      if (EqualsIgnoreCase(tail, cookie.host)) {
        return true;
      }
    }
  }
  return false;
}

bool PathMatches(std::string_view cookiePath,
                 std::string_view requestPath) noexcept {
  // Точный аналог CookieCommons::PathMatches из netwerk/cookie/CookieCommons.cpp.
  if (cookiePath.empty()) {
    return false;
  }
  if (cookiePath == requestPath) {
    return true;
  }
  if (requestPath.size() > cookiePath.size() &&
      requestPath.substr(0, cookiePath.size()) == cookiePath) {
    if (cookiePath.back() == '/') {
      return true;
    }
    if (requestPath[cookiePath.size()] == '/') {
      return true;
    }
  }
  return false;
}

std::string DefaultCookiePath(std::string_view requestPath) {
  // RFC 6265 §5.1.4:
  // 1) если путь пуст или не начинается с '/', вернуть "/";
  // 2) если в пути только один '/', вернуть "/";
  // 3) иначе обрезать до последнего '/' (не включая его).
  if (requestPath.empty() || requestPath.front() != '/') {
    return "/";
  }
  size_t lastSlash = requestPath.rfind('/');
  if (lastSlash == 0 || lastSlash == std::string_view::npos) {
    return "/";
  }
  return std::string(requestPath.substr(0, lastSlash));
}

std::optional<int64_t> ParseCookieDate(std::string_view input) noexcept {
  // Алгоритм RFC 6265 §5.1.1: разбиение по delimiter и извлечение 4 компонент.
  bool foundTime = false;
  bool foundDay = false;
  bool foundMonth = false;
  bool foundYear = false;

  int hour = 0, minute = 0, second = 0;
  int day = 0, month = 0, year = 0;

  size_t pos = 0;
  const size_t n = input.size();
  while (pos < n) {
    while (pos < n &&
           IsCookieDateDelimiter(static_cast<unsigned char>(input[pos]))) {
      ++pos;
    }
    if (pos >= n) break;
    size_t start = pos;
    while (pos < n &&
           !IsCookieDateDelimiter(static_cast<unsigned char>(input[pos]))) {
      ++pos;
    }
    std::string_view tok = input.substr(start, pos - start);

    if (!foundTime && ParseTimeToken(tok, hour, minute, second)) {
      foundTime = true;
    } else if (!foundDay && ParseLeadingDigits(tok, 1, 2, day)) {
      foundDay = true;
    } else if (!foundMonth) {
      int m = ParseMonthName(tok);
      if (m > 0) {
        month = m;
        foundMonth = true;
      } else if (!foundYear && ParseLeadingDigits(tok, 2, 4, year)) {
        foundYear = true;
      }
    } else if (!foundYear && ParseLeadingDigits(tok, 2, 4, year)) {
      foundYear = true;
    }
  }

  if (!foundTime || !foundDay || !foundMonth || !foundYear) {
    return std::nullopt;
  }

  // Правило 2-значных годов RFC 6265 §5.1.1 шаг 3.
  if (year >= 70 && year <= 99) {
    year += 1900;
  } else if (year >= 0 && year <= 69) {
    year += 2000;
  }

  if (year < 1601 || day < 1 ||
      static_cast<unsigned>(day) > DaysInMonth(year, static_cast<unsigned>(month)) ||
      hour > 23 || minute > 59 || second > 59) {
    return std::nullopt;
  }

  int64_t days =
      DaysFromCivil(year, static_cast<unsigned>(month), static_cast<unsigned>(day));
  return days * 86400LL + hour * 3600LL + minute * 60LL + second;
}

//-----------------------------------------------------------------------------
// CookieService
//-----------------------------------------------------------------------------

CookieService::CookieService(CookieStoreConfig config) : mConfig(config) {}

bool CookieService::IsIpLiteral(std::string_view host) noexcept {
  if (host.empty()) return false;
  if (host.front() == '[' || host.find(':') != std::string_view::npos) {
    return true;
  }
  // Проверка IPv4: только цифры и точки.
  bool hasDot = false;
  for (unsigned char c : host) {
    if (c == '.') {
      hasDot = true;
    } else if (!std::isdigit(c)) {
      return false;
    }
  }
  return hasDot;
}

std::string CookieService::NormalizeHost(std::string_view host) {
  std::string out;
  out.reserve(host.size());
  for (unsigned char c : host) {
    out.push_back(static_cast<char>(std::tolower(c)));
  }
  // Убираем хвостовую точку, если она одна.
  if (out.size() > 1 && out.back() == '.') {
    out.pop_back();
  }
  return out;
}

bool CookieService::HostMatchesDomain(std::string_view host,
                                      std::string_view domain) noexcept {
  if (EqualsIgnoreCase(host, domain)) {
    return true;
  }
  if (IsIpLiteral(host)) {
    return false;
  }
  if (host.size() > domain.size() + 1) {
    size_t diff = host.size() - domain.size();
    if (host[diff - 1] == '.' &&
        EqualsIgnoreCase(host.substr(diff), domain)) {
      return true;
    }
  }
  return false;
}

SetCookieStatus CookieService::SetCookieFromHeader(
    std::string_view originHost, std::string_view originPath, bool isHttps,
    std::string_view setCookieHeader, int64_t nowSec, bool fromHttpApi,
    std::string_view partitionKey) {
  if (setCookieHeader.size() > mConfig.maxCookieByteLength) {
    return SetCookieStatus::RejectedTooLarge;
  }
  if (HasInvalidControlChars(setCookieHeader)) {
    return SetCookieStatus::RejectedInvalidChars;
  }

  // Разбираем name-value пару до первой ';'.
  size_t semi = setCookieHeader.find(';');
  std::string_view nameValuePair = (semi == std::string_view::npos)
                                       ? setCookieHeader
                                       : setCookieHeader.substr(0, semi);

  std::string_view nameView;
  std::string_view valueView;
  size_t eq = nameValuePair.find('=');
  if (eq == std::string_view::npos) {
    nameView = {};
    valueView = TrimWsp(nameValuePair);
  } else {
    nameView = TrimWsp(nameValuePair.substr(0, eq));
    valueView = TrimWsp(nameValuePair.substr(eq + 1));
  }

  if (nameView.empty() && valueView.empty()) {
    return SetCookieStatus::RejectedEmptyNameAndValue;
  }
  if (nameView.size() + valueView.size() > mConfig.maxCookieByteLength) {
    return SetCookieStatus::RejectedTooLarge;
  }

  // Разбор атрибутов после ';'.
  bool hasMaxAge = false;
  int64_t maxAgeSec = 0;
  bool hasExpires = false;
  int64_t expiresEpoch = 0;
  std::string attrDomain;
  bool hasDomainAttr = false;
  std::string attrPath;
  bool hasPathAttr = false;
  bool isSecure = false;
  bool isHttpOnly = false;
  SameSite sameSite = SameSite::Lax;  // Современное поведение Firefox по умолчанию
  bool sameSiteExplicit = false;

  size_t pos = (semi == std::string_view::npos) ? setCookieHeader.size() : semi + 1;
  while (pos < setCookieHeader.size()) {
    size_t next = setCookieHeader.find(';', pos);
    std::string_view attr = (next == std::string_view::npos)
                                ? setCookieHeader.substr(pos)
                                : setCookieHeader.substr(pos, next - pos);
    pos = (next == std::string_view::npos) ? setCookieHeader.size() : next + 1;

    size_t aeq = attr.find('=');
    std::string_view aName =
        TrimWsp(aeq == std::string_view::npos ? attr : attr.substr(0, aeq));
    std::string_view aVal =
        (aeq == std::string_view::npos) ? std::string_view{} : TrimWsp(attr.substr(aeq + 1));

    if (EqualsIgnoreCase(aName, "expires")) {
      auto parsed = ParseCookieDate(aVal);
      if (parsed.has_value()) {
        hasExpires = true;
        expiresEpoch = *parsed;
      }
    } else if (EqualsIgnoreCase(aName, "max-age")) {
      if (!aVal.empty()) {
        size_t i = 0;
        bool neg = false;
        if (aVal[0] == '-') {
          neg = true;
          i = 1;
        }
        bool digitsOk = (i < aVal.size());
        int64_t val = 0;
        constexpr int64_t kMaxClamp = 400LL * 86400LL;  // RFC 6265bis: лимит 400 дней
        for (; i < aVal.size(); ++i) {
          if (!std::isdigit(static_cast<unsigned char>(aVal[i]))) {
            digitsOk = false;
            break;
          }
          if (val < kMaxClamp) {
            val = val * 10 + (aVal[i] - '0');
          }
        }
        if (digitsOk) {
          hasMaxAge = true;
          maxAgeSec = neg ? -1 : std::min(val, kMaxClamp);
        }
      }
    } else if (EqualsIgnoreCase(aName, "domain")) {
      if (!aVal.empty()) {
        std::string_view d = aVal;
        if (d.front() == '.') {
          d.remove_prefix(1);
        }
        if (!d.empty()) {
          attrDomain = NormalizeHost(d);
          hasDomainAttr = true;
        }
      }
    } else if (EqualsIgnoreCase(aName, "path")) {
      if (!aVal.empty() && aVal.front() == '/') {
        attrPath.assign(aVal);
        hasPathAttr = true;
      }
    } else if (EqualsIgnoreCase(aName, "secure")) {
      isSecure = true;
    } else if (EqualsIgnoreCase(aName, "httponly")) {
      isHttpOnly = true;
    } else if (EqualsIgnoreCase(aName, "samesite")) {
      if (EqualsIgnoreCase(aVal, "none")) {
        sameSite = SameSite::None;
        sameSiteExplicit = true;
      } else if (EqualsIgnoreCase(aVal, "strict")) {
        sameSite = SameSite::Strict;
        sameSiteExplicit = true;
      } else if (EqualsIgnoreCase(aVal, "lax")) {
        sameSite = SameSite::Lax;
        sameSiteExplicit = true;
      }
    }
  }

  // Не-HTTP API (например document.cookie) не может устанавливать HttpOnly.
  if (!fromHttpApi && isHttpOnly) {
    return SetCookieStatus::RejectedInvalidChars;
  }

  // Префиксы __Secure- и __Host- (RFC 6265bis §5.6).
  if (StartsWithIgnoreCase(nameView, "__secure-")) {
    if (!isSecure || !isHttps) {
      return SetCookieStatus::RejectedSecurePrefixRequiresHttps;
    }
  }
  if (StartsWithIgnoreCase(nameView, "__host-")) {
    if (!isSecure || !isHttps || hasDomainAttr || !hasPathAttr ||
        attrPath != "/") {
      return SetCookieStatus::RejectedHostPrefixInvalid;
    }
  }

  // SameSite=None требует флага Secure.
  if (mConfig.rejectSameSiteNoneWithoutSecure && sameSiteExplicit &&
      sameSite == SameSite::None && !isSecure) {
    return SetCookieStatus::RejectedSameSiteNoneRequiresSecure;
  }

  // Проверка и нормализация домена.
  std::string normOriginHost = NormalizeHost(originHost);
  if (normOriginHost.empty()) {
    return SetCookieStatus::RejectedDomainMismatch;
  }

  Cookie c;
  c.name.assign(nameView);
  c.value.assign(valueView);
  c.partitionKey.assign(partitionKey);
  c.isSecure = isSecure;
  c.isHttpOnly = isHttpOnly;
  c.sameSite = sameSite;

  if (hasDomainAttr) {
    // Запрещаем TLD без точек (например "com") и несовпадающие домены.
    if (attrDomain.find('.') == std::string::npos &&
        !EqualsIgnoreCase(attrDomain, normOriginHost)) {
      return SetCookieStatus::RejectedDomainMismatch;
    }
    if (!HostMatchesDomain(normOriginHost, attrDomain)) {
      return SetCookieStatus::RejectedDomainMismatch;
    }
    if (IsIpLiteral(normOriginHost)) {
      c.isDomain = false;
      c.host = normOriginHost;
    } else {
      c.isDomain = true;
      c.host = "." + attrDomain;
    }
  } else {
    c.isDomain = false;
    c.host = normOriginHost;
  }

  c.path = hasPathAttr ? attrPath : DefaultCookiePath(originPath);

  // Max-Age имеет приоритет над Expires (RFC 6265 §5.3 шаг 3).
  if (hasMaxAge) {
    c.isSession = false;
    c.expiry = (maxAgeSec <= 0) ? (nowSec - 1) : (nowSec + maxAgeSec);
  } else if (hasExpires) {
    c.isSession = false;
    constexpr int64_t kMaxClamp = 400LL * 86400LL;
    c.expiry = std::min(expiresEpoch, nowSec + kMaxClamp);
  } else {
    c.isSession = true;
    c.expiry = 0;
  }

  c.creationTime = ++mCreationSeq;
  c.lastAccessed = nowSec;

  // Поиск существующей cookie с тем же (name, host, path, partitionKey).
  for (auto it = mCookies.begin(); it != mCookies.end(); ++it) {
    if (it->name == c.name && EqualsIgnoreCase(it->host, c.host) &&
        it->path == c.path && it->partitionKey == c.partitionKey) {
      // Небезопасный HTTP-источник не может перезаписывать Secure-cookie.
      if (it->isSecure && !isHttps) {
        return SetCookieStatus::RejectedSecureOverwriteFromHttp;
      }
      // Не-HTTP API не может перезаписать HttpOnly-cookie.
      if (it->isHttpOnly && !fromHttpApi) {
        return SetCookieStatus::RejectedInvalidChars;
      }
      if (c.IsExpired(nowSec)) {
        mCookies.erase(it);
        return SetCookieStatus::Deleted;
      }
      // Сохраняем исходный creationTime по RFC 6265 §5.3 шаг 11.3.
      c.creationTime = it->creationTime;
      *it = std::move(c);
      return SetCookieStatus::Accepted;
    }
  }

  if (c.IsExpired(nowSec)) {
    return SetCookieStatus::Deleted;
  }

  std::string rawHostCopy(c.RawHost());
  mCookies.push_back(std::move(c));
  EvictIfNeeded(rawHostCopy, nowSec);
  return SetCookieStatus::Accepted;
}

std::vector<Cookie> CookieService::GetMatchingCookies(
    std::string_view host, std::string_view path, bool isHttps,
    bool isSameSiteRequest, bool isTopLevelNavigation, int64_t nowSec,
    bool forHttpApi, std::string_view partitionKey) {
  PurgeExpired(nowSec);
  std::string normHost = NormalizeHost(host);
  std::string_view effectivePath = path.empty() ? std::string_view("/") : path;

  std::vector<Cookie*> matched;
  for (auto& c : mCookies) {
    if (c.partitionKey != partitionKey) continue;
    if (!DomainMatches(c, normHost)) continue;
    if (!PathMatches(c.path, effectivePath)) continue;
    if (c.isSecure && !isHttps) continue;
    if (c.isHttpOnly && !forHttpApi) continue;

    // Проверка SameSite (Strict / Lax / None).
    if (!isSameSiteRequest) {
      if (c.sameSite == SameSite::Strict) {
        continue;
      }
      if (c.sameSite == SameSite::Lax && !isTopLevelNavigation) {
        continue;
      }
    }

    c.lastAccessed = nowSec;
    matched.push_back(&c);
  }

  // Сортировка по RFC 6265 §5.4: более длинный путь — раньше,
  // при равной длине пути — более раннее время создания.
  std::sort(matched.begin(), matched.end(),
            [](const Cookie* a, const Cookie* b) {
              if (a->path.size() != b->path.size()) {
                return a->path.size() > b->path.size();
              }
              return a->creationTime < b->creationTime;
            });

  std::vector<Cookie> result;
  result.reserve(matched.size());
  for (const Cookie* c : matched) {
    result.push_back(*c);
  }
  return result;
}

std::string CookieService::GetCookieHeader(
    std::string_view host, std::string_view path, bool isHttps,
    bool isSameSiteRequest, bool isTopLevelNavigation, int64_t nowSec,
    bool forHttpApi, std::string_view partitionKey) {
  auto cookies = GetMatchingCookies(host, path, isHttps, isSameSiteRequest,
                                    isTopLevelNavigation, nowSec, forHttpApi,
                                    partitionKey);
  std::string header;
  for (size_t i = 0; i < cookies.size(); ++i) {
    if (i > 0) {
      header.append("; ");
    }
    if (!cookies[i].name.empty()) {
      header.append(cookies[i].name);
      header.push_back('=');
    }
    header.append(cookies[i].value);
  }
  return header;
}

size_t CookieService::PurgeExpired(int64_t nowSec) {
  size_t before = mCookies.size();
  mCookies.erase(std::remove_if(mCookies.begin(), mCookies.end(),
                                [nowSec](const Cookie& c) {
                                  return c.IsExpired(nowSec);
                                }),
                 mCookies.end());
  return before - mCookies.size();
}

size_t CookieService::ClearSessionCookies() {
  size_t before = mCookies.size();
  mCookies.erase(std::remove_if(mCookies.begin(), mCookies.end(),
                                [](const Cookie& c) { return c.isSession; }),
                 mCookies.end());
  return before - mCookies.size();
}

size_t CookieService::ClearForHost(std::string_view host) {
  std::string normHost = NormalizeHost(host);
  size_t before = mCookies.size();
  mCookies.erase(
      std::remove_if(mCookies.begin(), mCookies.end(),
                     [&normHost](const Cookie& c) {
                       return EqualsIgnoreCase(c.RawHost(), normHost);
                     }),
      mCookies.end());
  return before - mCookies.size();
}

void CookieService::ClearAll() { mCookies.clear(); }

namespace {

std::string EscapeCookieJson(std::string_view s) {
  std::string out;
  out.reserve(s.size() + 8);
  for (unsigned char c : s) {
    switch (c) {
      case '"': out += "\\\""; break;
      case '\\': out += "\\\\"; break;
      case '\n': out += "\\n"; break;
      case '\r': out += "\\r"; break;
      case '\t': out += "\\t"; break;
      default:
        if (c < 0x20) {
          out.push_back(' ');
        } else {
          out.push_back(static_cast<char>(c));
        }
        break;
    }
  }
  return out;
}

void SkipJsonWs(std::string_view s, size_t& i) {
  while (i < s.size() && (s[i] == ' ' || s[i] == '\t' || s[i] == '\r' || s[i] == '\n')) {
    ++i;
  }
}

bool ParseJsonString(std::string_view s, size_t& i, std::string& out) {
  SkipJsonWs(s, i);
  if (i >= s.size() || s[i] != '"') return false;
  ++i;
  out.clear();
  while (i < s.size()) {
    char c = s[i++];
    if (c == '"') return true;
    if (c == '\\' && i < s.size()) {
      char e = s[i++];
      switch (e) {
        case '"': out.push_back('"'); break;
        case '\\': out.push_back('\\'); break;
        case '/': out.push_back('/'); break;
        case 'n': out.push_back('\n'); break;
        case 'r': out.push_back('\r'); break;
        case 't': out.push_back('\t'); break;
        default: out.push_back(e); break;
      }
    } else {
      out.push_back(c);
    }
  }
  return false;
}

bool ParseJsonInt64(std::string_view s, size_t& i, int64_t& out) {
  SkipJsonWs(s, i);
  if (i >= s.size()) return false;
  size_t start = i;
  if (s[i] == '-') ++i;
  if (i >= s.size() || !std::isdigit(static_cast<unsigned char>(s[i]))) return false;
  while (i < s.size() && std::isdigit(static_cast<unsigned char>(s[i]))) ++i;
  std::string tmp(s.substr(start, i - start));
  out = std::strtoll(tmp.c_str(), nullptr, 10);
  return true;
}

bool ParseJsonBool(std::string_view s, size_t& i, bool& out) {
  SkipJsonWs(s, i);
  if (s.substr(i, 4) == "true") {
    out = true;
    i += 4;
    return true;
  }
  if (s.substr(i, 5) == "false") {
    out = false;
    i += 5;
    return true;
  }
  return false;
}

void SkipJsonValue(std::string_view s, size_t& i) {
  SkipJsonWs(s, i);
  if (i >= s.size()) return;
  if (s[i] == '"') {
    std::string dummy;
    ParseJsonString(s, i, dummy);
    return;
  }
  if (s[i] == '{' || s[i] == '[') {
    char open = s[i++];
    char close = (open == '{') ? '}' : ']';
    int depth = 1;
    while (i < s.size() && depth > 0) {
      if (s[i] == '"') {
        std::string dummy;
        ParseJsonString(s, i, dummy);
        continue;
      }
      if (s[i] == open) ++depth;
      else if (s[i] == close) --depth;
      ++i;
    }
    return;
  }
  while (i < s.size() && s[i] != ',' && s[i] != '}' && s[i] != ']') ++i;
}

}  // namespace

std::string CookieService::SerializeJson(bool includeSession) const {
  std::ostringstream oss;
  oss << "{\"version\":1,\"cookies\":[";
  bool first = true;
  for (const auto& c : mCookies) {
    if (!includeSession && c.isSession) continue;
    if (!first) oss << ",";
    first = false;
    oss << "{\"name\":\"" << EscapeCookieJson(c.name)
        << "\",\"value\":\"" << EscapeCookieJson(c.value)
        << "\",\"host\":\"" << EscapeCookieJson(c.host)
        << "\",\"path\":\"" << EscapeCookieJson(c.path)
        << "\",\"partitionKey\":\"" << EscapeCookieJson(c.partitionKey)
        << "\",\"creationTime\":" << c.creationTime
        << ",\"lastAccessed\":" << c.lastAccessed
        << ",\"expiry\":" << c.expiry
        << ",\"isSession\":" << (c.isSession ? "true" : "false")
        << ",\"isSecure\":" << (c.isSecure ? "true" : "false")
        << ",\"isHttpOnly\":" << (c.isHttpOnly ? "true" : "false")
        << ",\"isDomain\":" << (c.isDomain ? "true" : "false")
        << ",\"sameSite\":" << static_cast<int>(c.sameSite) << "}";
  }
  oss << "]}";
  return oss.str();
}

size_t CookieService::DeserializeJson(std::string_view json, int64_t nowSec) {
  auto pos = json.find("\"cookies\"");
  if (pos == std::string_view::npos) return 0;
  size_t i = json.find('[', pos);
  if (i == std::string_view::npos) return 0;
  ++i;

  size_t loaded = 0;
  while (i < json.size()) {
    SkipJsonWs(json, i);
    if (i >= json.size() || json[i] == ']') break;
    if (json[i] == ',') {
      ++i;
      continue;
    }
    if (json[i] != '{') break;
    ++i;

    Cookie c;
    while (i < json.size()) {
      SkipJsonWs(json, i);
      if (i >= json.size() || json[i] == '}') {
        if (i < json.size()) ++i;
        break;
      }
      if (json[i] == ',') {
        ++i;
        continue;
      }
      std::string key;
      if (!ParseJsonString(json, i, key)) break;
      SkipJsonWs(json, i);
      if (i >= json.size() || json[i] != ':') break;
      ++i;

      if (key == "name") ParseJsonString(json, i, c.name);
      else if (key == "value") ParseJsonString(json, i, c.value);
      else if (key == "host") ParseJsonString(json, i, c.host);
      else if (key == "path") ParseJsonString(json, i, c.path);
      else if (key == "partitionKey") ParseJsonString(json, i, c.partitionKey);
      else if (key == "creationTime") ParseJsonInt64(json, i, c.creationTime);
      else if (key == "lastAccessed") ParseJsonInt64(json, i, c.lastAccessed);
      else if (key == "expiry") ParseJsonInt64(json, i, c.expiry);
      else if (key == "isSession") ParseJsonBool(json, i, c.isSession);
      else if (key == "isSecure") ParseJsonBool(json, i, c.isSecure);
      else if (key == "isHttpOnly") ParseJsonBool(json, i, c.isHttpOnly);
      else if (key == "isDomain") ParseJsonBool(json, i, c.isDomain);
      else if (key == "sameSite") {
        int64_t ss = 1;
        if (ParseJsonInt64(json, i, ss) && ss >= 0 && ss <= 2) {
          c.sameSite = static_cast<SameSite>(ss);
        }
      } else {
        SkipJsonValue(json, i);
      }
    }

    if (c.name.empty() || c.host.empty()) continue;
    if (nowSec > 0 && c.IsExpired(nowSec)) continue;

    // Заменяем существующую cookie с тем же (name, host, path, partitionKey)
    auto it = std::find_if(mCookies.begin(), mCookies.end(), [&](const Cookie& ex) {
      return ex.name == c.name && ex.host == c.host && ex.path == c.path &&
             ex.partitionKey == c.partitionKey;
    });
    if (it != mCookies.end()) {
      *it = std::move(c);
    } else {
      mCookies.push_back(std::move(c));
    }
    ++loaded;
  }
  return loaded;
}

void CookieService::EvictIfNeeded(std::string_view rawHost, int64_t nowSec) {
  PurgeExpired(nowSec);

  // 1. Вытеснение в пределах одного хоста (наиболее старая по lastAccessed).
  auto countForHost = [&]() -> size_t {
    size_t n = 0;
    for (const auto& c : mCookies) {
      if (EqualsIgnoreCase(c.RawHost(), rawHost)) ++n;
    }
    return n;
  };
  while (countForHost() > mConfig.maxCookiesPerHost) {
    auto victim = mCookies.end();
    for (auto it = mCookies.begin(); it != mCookies.end(); ++it) {
      if (!EqualsIgnoreCase(it->RawHost(), rawHost)) continue;
      if (victim == mCookies.end() ||
          it->lastAccessed < victim->lastAccessed ||
          (it->lastAccessed == victim->lastAccessed &&
           it->creationTime < victim->creationTime)) {
        victim = it;
      }
    }
    if (victim == mCookies.end()) break;
    mCookies.erase(victim);
  }

  // 2. Глобальный лимит хранилища cookies.
  while (mCookies.size() > mConfig.maxTotalCookies) {
    auto victim = std::min_element(
        mCookies.begin(), mCookies.end(),
        [](const Cookie& a, const Cookie& b) {
          if (a.lastAccessed != b.lastAccessed) {
            return a.lastAccessed < b.lastAccessed;
          }
          return a.creationTime < b.creationTime;
        });
    if (victim == mCookies.end()) break;
    mCookies.erase(victim);
  }
}

}  // namespace network::cookie
