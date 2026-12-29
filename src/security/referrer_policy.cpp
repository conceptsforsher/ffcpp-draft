/* MPL 2.0 - security/referrer_policy
 *
 * Реализация W3C Referrer Policy поверх security::Origin.
 */
#include "security/referrer_policy.hpp"

#include <algorithm>
#include <cstdlib>
#include <vector>

#include "security/origin.hpp"

namespace security {

namespace {

constexpr size_t kMaxReferrerUrlLength = 4096;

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

std::string_view TrimHttpWs(std::string_view s) noexcept {
  while (!s.empty() &&
         (s.front() == ' ' || s.front() == '\t' || s.front() == '\r' ||
          s.front() == '\n')) {
    s.remove_prefix(1);
  }
  while (!s.empty() &&
         (s.back() == ' ' || s.back() == '\t' || s.back() == '\r' ||
          s.back() == '\n')) {
    s.remove_suffix(1);
  }
  return s;
}

struct ParsedHttpUrl {
  std::string scheme;  // нижний регистр
  std::string originSerialized;  // "scheme://host[:port]"
  std::string withoutFragment;   // без userinfo@ и без #fragment
  bool valid{false};
};

// Разбор HTTP(S)-URL с очисткой userinfo и #fragment (по W3C Referrer Policy §6.1).
ParsedHttpUrl ParseForReferrer(std::string_view rawUrl) {
  ParsedHttpUrl res;
  std::string_view trimmed = TrimHttpWs(rawUrl);
  if (trimmed.empty()) return res;

  // Удаляем #fragment (включая пустой фрагмент с завершающим '#')
  std::string_view noFrag = trimmed;
  if (auto hashPos = noFrag.find('#'); hashPos != std::string_view::npos) {
    noFrag = noFrag.substr(0, hashPos);
  }

  // Выделяем схему до ":"
  size_t colon = noFrag.find(':');
  if (colon == std::string_view::npos || colon == 0) return res;
  std::string scheme = ToLowerAscii(noFrag.substr(0, colon));
  if (scheme != "http" && scheme != "https") {
    return res;
  }

  // Проверка синтаксиса схемы
  for (size_t i = 0; i < scheme.size(); ++i) {
    char c = scheme[i];
    bool ok = (i == 0) ? (c >= 'a' && c <= 'z')
                       : ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
                          c == '+' || c == '-' || c == '.');
    if (!ok) return res;
  }

  // После "scheme:" ожидаем "//authority..."
  std::string_view afterScheme = noFrag.substr(colon + 1);
  if (afterScheme.size() < 2 || afterScheme[0] != '/' || afterScheme[1] != '/') {
    return res;
  }
  std::string_view authorityAndPath = afterScheme.substr(2);

  size_t pathStart = authorityAndPath.find_first_of("/?");
  std::string_view authority =
      (pathStart == std::string_view::npos)
          ? authorityAndPath
          : authorityAndPath.substr(0, pathStart);
  std::string_view pathAndQuery =
      (pathStart == std::string_view::npos)
          ? std::string_view()
          : authorityAndPath.substr(pathStart);

  // Удаляем userinfo@ (всё до последнего '@' в authority)
  if (auto atPos = authority.rfind('@'); atPos != std::string_view::npos) {
    authority = authority.substr(atPos + 1);
  }
  if (authority.empty()) return res;

  // Строим Origin через security::Origin::fromUrl для канонической сериализации
  std::string originFull = scheme + "://" + std::string(authority);
  Origin origin = Origin::fromUrl(originFull);
  if (origin.opaque) return res;

  res.scheme = origin.scheme;
  res.originSerialized = origin.serialize();

  // Формируем URL без userinfo@ и без #fragment
  res.withoutFragment.reserve(res.scheme.size() + 3 + authority.size() +
                              pathAndQuery.size());
  res.withoutFragment.append(res.scheme);
  res.withoutFragment.append("://");
  res.withoutFragment.append(authority);
  if (pathAndQuery.empty()) {
    res.withoutFragment.push_back('/');
  } else if (pathAndQuery.front() == '?') {
    res.withoutFragment.push_back('/');
    res.withoutFragment.append(pathAndQuery);
  } else {
    res.withoutFragment.append(pathAndQuery);
  }
  res.valid = true;
  return res;
}

// Получение Origin-части для применения политики origin (включая дефолтный порт).
std::string FormatOriginForReferrer(const ParsedHttpUrl& parsed) {
  std::string out = parsed.originSerialized;
  if (!out.empty() && out.back() != '/') {
    out.push_back('/');
  }
  return out;
}

// Проверка, является ли схема локальной/не-сетевой (W3C Referrer Policy §4).
bool IsNonNetworkScheme(std::string_view scheme) noexcept {
  return scheme == "about" || scheme == "data" || scheme == "blob" ||
         scheme == "file" || scheme == "javascript" || scheme == "mailto" ||
         scheme == "tel" || scheme == "urn" || scheme == "view-source";
}

// Получение схемы URL в нижнем регистре (пусто, если схема отсутствует).
std::string ExtractSchemeLower(std::string_view url) {
  size_t colon = url.find(':');
  if (colon == std::string_view::npos || colon == 0) return "";
  return ToLowerAscii(url.substr(0, colon));
}

// Проверка понижения схемы (downgrade): https -> http (и wss -> ws).
bool IsSchemeDowngrade(std::string_view docScheme,
                       std::string_view targetScheme) noexcept {
  if (docScheme == "https" && targetScheme == "http") return true;
  if (docScheme == "wss" && targetScheme == "ws") return true;
  return false;
}

// Проверка, является ли URL локальным/loopback (potentially trustworthy без TLS).
bool IsLocalOrNonNetworkUrl(std::string_view url) {
  std::string scheme = ExtractSchemeLower(url);
  if (scheme.empty() || IsNonNetworkScheme(scheme)) {
    return true;
  }
  Origin o = Origin::fromUrl(url);
  if (o.opaque) {
    return true;
  }
  if (o.host == "localhost" || o.host == "127.0.0.1" || o.host == "[::1]") {
    return true;
  }
  if (o.host.size() > 10 &&
      o.host.compare(o.host.size() - 10, 10, ".localhost") == 0) {
    return true;
  }
  if (o.host.rfind("127.", 0) == 0) return true;
  return false;
}

}  // namespace

std::string_view ReferrerPolicyToString(ReferrerPolicy policy) noexcept {
  switch (policy) {
    case ReferrerPolicy::Empty: return "";
    case ReferrerPolicy::NoReferrer: return "no-referrer";
    case ReferrerPolicy::NoReferrerWhenDowngrade:
      return "no-referrer-when-downgrade";
    case ReferrerPolicy::Origin: return "origin";
    case ReferrerPolicy::OriginWhenCrossOrigin: return "origin-when-cross-origin";
    case ReferrerPolicy::SameOrigin: return "same-origin";
    case ReferrerPolicy::StrictOrigin: return "strict-origin";
    case ReferrerPolicy::StrictOriginWhenCrossOrigin:
      return "strict-origin-when-cross-origin";
    case ReferrerPolicy::UnsafeUrl: return "unsafe-url";
  }
  return "";
}

ReferrerPolicy ParseReferrerPolicyToken(std::string_view token,
                                        bool allowLegacyTokens) noexcept {
  std::string_view trimmed = TrimHttpWs(token);
  if (trimmed.empty()) return ReferrerPolicy::Empty;

  // Приведение к нижнему регистру без динамического выделения там, где возможно
  char buf[64];
  std::string heap;
  std::string_view lower;
  if (trimmed.size() <= sizeof(buf)) {
    for (size_t i = 0; i < trimmed.size(); ++i) {
      unsigned char c = static_cast<unsigned char>(trimmed[i]);
      buf[i] = (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a')
                                      : static_cast<char>(c);
    }
    lower = std::string_view(buf, trimmed.size());
  } else {
    heap = ToLowerAscii(trimmed);
    lower = heap;
  }

  if (lower == "no-referrer") return ReferrerPolicy::NoReferrer;
  if (lower == "no-referrer-when-downgrade") {
    return ReferrerPolicy::NoReferrerWhenDowngrade;
  }
  if (lower == "origin") return ReferrerPolicy::Origin;
  if (lower == "origin-when-cross-origin") {
    return ReferrerPolicy::OriginWhenCrossOrigin;
  }
  if (lower == "same-origin") return ReferrerPolicy::SameOrigin;
  if (lower == "strict-origin") return ReferrerPolicy::StrictOrigin;
  if (lower == "strict-origin-when-cross-origin") {
    return ReferrerPolicy::StrictOriginWhenCrossOrigin;
  }
  if (lower == "unsafe-url") return ReferrerPolicy::UnsafeUrl;

  if (allowLegacyTokens) {
    if (lower == "never") return ReferrerPolicy::NoReferrer;
    if (lower == "always") return ReferrerPolicy::UnsafeUrl;
    if (lower == "default") {
      return ReferrerPolicy::NoReferrerWhenDowngrade;
    }
    if (lower == "origin-when-crossorigin") {
      return ReferrerPolicy::OriginWhenCrossOrigin;
    }
  }

  return ReferrerPolicy::Empty;
}

ReferrerPolicy ParseReferrerPolicyHeader(std::string_view headerValue) noexcept {
  ReferrerPolicy result = ReferrerPolicy::Empty;
  size_t pos = 0;
  while (pos <= headerValue.size()) {
    size_t comma = headerValue.find(',', pos);
    std::string_view part =
        (comma == std::string_view::npos)
            ? headerValue.substr(pos)
            : headerValue.substr(pos, comma - pos);
    ReferrerPolicy parsed = ParseReferrerPolicyToken(part, false);
    if (parsed != ReferrerPolicy::Empty) {
      result = parsed;
    }
    if (comma == std::string_view::npos) break;
    pos = comma + 1;
  }
  return result;
}

std::string StripUrlForReferrer(std::string_view url, bool originOnly) {
  ParsedHttpUrl parsed = ParseForReferrer(url);
  if (!parsed.valid) {
    return "";
  }

  if (originOnly) {
    return FormatOriginForReferrer(parsed);
  }

  // По умолчанию путь удаляется всегда (strict-origin-when-cross-origin),
  // если только не передан полный URL с явным запросом и длиной <= 4096.
  // Для перегрузки StripUrlForReferrer(url, originOnly):
  //   originOnly == true  -> "scheme://host[:port]/"
  //   originOnly == false -> очищенный URL без userinfo/#fragment,
  //                          при длине > 4096 обрезается до origin.
  if (parsed.withoutFragment.size() > kMaxReferrerUrlLength) {
    return FormatOriginForReferrer(parsed);
  }
  return parsed.withoutFragment;
}

std::string ComputeReferrer(std::string_view documentUrl,
                            std::string_view targetUrl,
                            ReferrerPolicy policy) {
  if (policy == ReferrerPolicy::Empty) {
    policy = ReferrerPolicy::StrictOriginWhenCrossOrigin;
  }

  if (policy == ReferrerPolicy::NoReferrer) {
    return "";
  }

  // Проверка document origin
  Origin docOrigin = Origin::fromUrl(documentUrl);
  std::string docScheme = ExtractSchemeLower(documentUrl);
  if (docOrigin.opaque || IsNonNetworkScheme(docScheme)) {
    return "";
  }

  ParsedHttpUrl docParsed = ParseForReferrer(documentUrl);
  if (!docParsed.valid) {
    return "";
  }

  std::string targetScheme = ExtractSchemeLower(targetUrl);
  bool isDowngrade = IsSchemeDowngrade(docScheme, targetScheme);
  bool isLocal = IsLocalOrNonNetworkUrl(targetUrl);

  // Сравнение same-origin: target сначала пробуем как сетевой URL, если opaque —
  // сверяем сериализованные origin (например, для about:blank/alocal).
  bool isSameOrigin = false;
  if (IsNonNetworkScheme(targetScheme) || targetScheme.empty()) {
    // Нестандартная/не-сетевая цель: по умолчанию не считаем same-origin с http(s)
    isSameOrigin = false;
  } else {
    Origin targetOrigin = Origin::fromUrl(targetUrl);
    isSameOrigin = !targetOrigin.opaque && docOrigin.isSameOrigin(targetOrigin);
  }

  // Полный Referrer (с путём/query, без userinfo/#fragment)
  auto fullReferrer = [&]() -> std::string {
    if (docParsed.withoutFragment.size() > kMaxReferrerUrlLength) {
      return FormatOriginForReferrer(docParsed);
    }
    return docParsed.withoutFragment;
  };
  auto originReferrer = [&]() -> std::string {
    return FormatOriginForReferrer(docParsed);
  };

  switch (policy) {
    case ReferrerPolicy::NoReferrer:
      return "";

    case ReferrerPolicy::NoReferrerWhenDowngrade:
      return isDowngrade ? "" : fullReferrer();

    case ReferrerPolicy::Origin:
      return originReferrer();

    case ReferrerPolicy::UnsafeUrl:
      return fullReferrer();

    case ReferrerPolicy::SameOrigin:
      return isSameOrigin ? fullReferrer() : "";

    case ReferrerPolicy::OriginWhenCrossOrigin:
      return isSameOrigin ? fullReferrer() : originReferrer();

    case ReferrerPolicy::StrictOrigin:
      if (isDowngrade) return "";
      return originReferrer();

    case ReferrerPolicy::StrictOriginWhenCrossOrigin:
      if (isDowngrade) return "";
      return isSameOrigin ? fullReferrer() : originReferrer();

    case ReferrerPolicy::Empty:
      // Недостижимо (нормализовано выше)
      return "";
  }

  (void)isLocal;
  return "";
}

}  // namespace security
