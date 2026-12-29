/* MPL 2.0 - extensions/match_pattern
 *
 * Реализация Mozilla MatchPattern (архитектурный перевод
 * toolkit/components/extensions/MatchPattern.{h,cpp} из Firefox):
 *   - Поддержка <all_urls>
 *   - Схемы: '*', 'http', 'https', 'ws', 'wss', 'file', 'ftp', 'data'
 *   - Хосты: '*', '*.domain.tld' (совпадает с domain.tld и любым субдоменом),
 *     точный хост (регистронезависимо)
 *   - Пути с glob-подстановками '*' (игнорируя #fragment по спецификации)
 *   - Наборы MatchPatternSet с поддержкой исключений exclude_matches
 */
#pragma once

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace extensions {

class MatchPattern {
 public:
  static std::optional<MatchPattern> parse(std::string_view pattern);

  bool matches(std::string_view url) const;
  const std::string& rawPattern() const noexcept { return mRaw; }
  bool isAllUrls() const noexcept { return mAllUrls; }

 private:
  std::string mRaw;
  bool mAllUrls{false};
  std::string mScheme;     // "*" или конкретная схема
  bool mAnyHost{false};
  bool mMatchSubdomains{false};
  std::string mHost;       // в нижнем регистре
  std::string mPathGlob;   // начинается с '/'
};

class MatchPatternSet {
 public:
  bool addPattern(std::string_view pattern);
  bool addExcludePattern(std::string_view pattern);

  bool matches(std::string_view url) const;
  bool empty() const noexcept { return mIncludes.empty(); }
  size_t includeCount() const noexcept { return mIncludes.size(); }

 private:
  std::vector<MatchPattern> mIncludes;
  std::vector<MatchPattern> mExcludes;
};

}  // namespace extensions
