/* MPL 2.0 - extensions/match_pattern
 *
 * Реализация MatchPattern и MatchPatternSet по спецификации WebExtensions / MDN.
 */
#include "extensions/match_pattern.hpp"

#include <algorithm>
#include <cctype>

namespace extensions {

namespace {

std::string ToLowerAscii(std::string_view s) {
  std::string out;
  out.reserve(s.size());
  for (unsigned char c : s) out.push_back(static_cast<char>(std::tolower(c)));
  return out;
}

// Сопоставление строки с glob-маской, содержащей '*' (за O(N + M) без экспоненты).
bool GlobMatch(std::string_view pattern, std::string_view text) noexcept {
  size_t p = 0, t = 0;
  size_t starP = std::string_view::npos;
  size_t starT = 0;
  while (t < text.size()) {
    if (p < pattern.size() && pattern[p] == text[t]) {
      ++p;
      ++t;
    } else if (p < pattern.size() && pattern[p] == '*') {
      starP = p++;
      starT = t;
    } else if (starP != std::string_view::npos) {
      p = starP + 1;
      t = ++starT;
    } else {
      return false;
    }
  }
  while (p < pattern.size() && pattern[p] == '*') ++p;
  return p == pattern.size();
}

}  // namespace

std::optional<MatchPattern> MatchPattern::parse(std::string_view pattern) {
  if (pattern.empty()) return std::nullopt;
  MatchPattern mp;
  mp.mRaw = std::string(pattern);

  if (pattern == "<all_urls>") {
    mp.mAllUrls = true;
    return mp;
  }

  auto sep = pattern.find("://");
  if (sep == std::string_view::npos || sep == 0) return std::nullopt;

  mp.mScheme = ToLowerAscii(pattern.substr(0, sep));
  if (mp.mScheme != "*" && mp.mScheme != "http" && mp.mScheme != "https" &&
      mp.mScheme != "ws" && mp.mScheme != "wss" && mp.mScheme != "file" &&
      mp.mScheme != "ftp" && mp.mScheme != "data") {
    return std::nullopt;
  }

  std::string_view rest = pattern.substr(sep + 3);
  auto slash = rest.find('/');
  if (slash == std::string_view::npos) return std::nullopt;

  std::string_view hostPart = rest.substr(0, slash);
  mp.mPathGlob = std::string(rest.substr(slash));

  if (mp.mScheme == "file") {
    // Для file:// хост может быть пустым ("file:///path/*")
    mp.mAnyHost = hostPart.empty() || hostPart == "*";
    mp.mHost = ToLowerAscii(hostPart);
    return mp;
  }

  if (hostPart.empty()) return std::nullopt;
  if (hostPart == "*") {
    mp.mAnyHost = true;
  } else if (hostPart.rfind("*.", 0) == 0) {
    mp.mMatchSubdomains = true;
    mp.mHost = ToLowerAscii(hostPart.substr(2));
    if (mp.mHost.empty() || mp.mHost.find('*') != std::string::npos) {
      return std::nullopt;
    }
  } else {
    if (hostPart.find('*') != std::string::npos) return std::nullopt;
    mp.mHost = ToLowerAscii(hostPart);
  }
  return mp;
}

bool MatchPattern::matches(std::string_view url) const {
  // Отбрасываем #fragment по спецификации MatchPattern
  if (auto hash = url.find('#'); hash != std::string_view::npos) {
    url = url.substr(0, hash);
  }

  auto sep = url.find("://");
  if (sep == std::string_view::npos) return false;
  std::string scheme = ToLowerAscii(url.substr(0, sep));

  if (mAllUrls) {
    return scheme == "http" || scheme == "https" || scheme == "ws" ||
           scheme == "wss" || scheme == "ftp" || scheme == "file";
  }

  // Проверка схемы: '*' соответствует http, https, ws, wss
  if (mScheme == "*") {
    if (scheme != "http" && scheme != "https" && scheme != "ws" && scheme != "wss") {
      return false;
    }
  } else if (scheme != mScheme) {
    return false;
  }

  std::string_view rest = url.substr(sep + 3);
  auto slash = rest.find('/');
  std::string_view auth = (slash == std::string_view::npos) ? rest : rest.substr(0, slash);
  std::string_view path = (slash == std::string_view::npos) ? "/" : rest.substr(slash);

  // Извлекаем хост без userinfo@ и :port
  if (auto at = auth.rfind('@'); at != std::string_view::npos) {
    auth = auth.substr(at + 1);
  }
  std::string host;
  if (!auth.empty() && auth.front() == '[') {
    auto rb = auth.find(']');
    host = ToLowerAscii(rb == std::string_view::npos ? auth : auth.substr(0, rb + 1));
  } else {
    auto col = auth.rfind(':');
    host = ToLowerAscii(col == std::string_view::npos ? auth : auth.substr(0, col));
  }

  // Проверка хоста
  if (!mAnyHost) {
    if (mMatchSubdomains) {
      // В Mozilla MatchPattern "*.example.com" совпадает И с "example.com", И с "a.b.example.com"!
      bool exact = (host == mHost);
      bool sub = (host.size() > mHost.size() + 1 &&
                  host[host.size() - mHost.size() - 1] == '.' &&
                  host.compare(host.size() - mHost.size(), mHost.size(), mHost) == 0);
      if (!exact && !sub) return false;
    } else if (host != mHost) {
      return false;
    }
  }

  return GlobMatch(mPathGlob, path);
}

bool MatchPatternSet::addPattern(std::string_view pattern) {
  auto parsed = MatchPattern::parse(pattern);
  if (!parsed) return false;
  mIncludes.push_back(std::move(*parsed));
  return true;
}

bool MatchPatternSet::addExcludePattern(std::string_view pattern) {
  auto parsed = MatchPattern::parse(pattern);
  if (!parsed) return false;
  mExcludes.push_back(std::move(*parsed));
  return true;
}

bool MatchPatternSet::matches(std::string_view url) const {
  bool inc = false;
  for (const auto& p : mIncludes) {
    if (p.matches(url)) { inc = true; break; }
  }
  if (!inc) return false;
  for (const auto& ex : mExcludes) {
    if (ex.matches(url)) return false;
  }
  return true;
}

}  // namespace extensions
