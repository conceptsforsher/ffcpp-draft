/* MPL 2.0 - platform/locale
 *
 * Реализация разбора, канонизации и согласования языковых тегов BCP-47.
 */

#include "platform/locale/locale.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <set>

namespace platform {

namespace {

inline bool IsAsciiAlpha(char c) noexcept {
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

inline bool IsAsciiDigit(char c) noexcept { return c >= '0' && c <= '9'; }

inline bool IsAsciiAlnum(char c) noexcept { return IsAsciiAlpha(c) || IsAsciiDigit(c); }

std::string ToLowerAscii(std::string_view s) {
  std::string out;
  out.reserve(s.size());
  for (char c : s) {
    if (c >= 'A' && c <= 'Z') {
      out.push_back(static_cast<char>(c - 'A' + 'a'));
    } else {
      out.push_back(c);
    }
  }
  return out;
}

std::string ToUpperAscii(std::string_view s) {
  std::string out;
  out.reserve(s.size());
  for (char c : s) {
    if (c >= 'a' && c <= 'z') {
      out.push_back(static_cast<char>(c - 'a' + 'A'));
    } else {
      out.push_back(c);
    }
  }
  return out;
}

std::string ToTitleAscii(std::string_view s) {
  std::string out = ToLowerAscii(s);
  if (!out.empty() && out[0] >= 'a' && out[0] <= 'z') {
    out[0] = static_cast<char>(out[0] - 'a' + 'A');
  }
  return out;
}

std::string_view TrimWhitespace(std::string_view s) {
  size_t begin = 0;
  while (begin < s.size() && (s[begin] == ' ' || s[begin] == '\t' ||
                              s[begin] == '\r' || s[begin] == '\n')) {
    ++begin;
  }
  size_t end = s.size();
  while (end > begin && (s[end - 1] == ' ' || s[end - 1] == '\t' ||
                         s[end - 1] == '\r' || s[end - 1] == '\n')) {
    --end;
  }
  return s.substr(begin, end - begin);
}

std::vector<std::string_view> SplitByChar(std::string_view s, char sep) {
  std::vector<std::string_view> parts;
  size_t start = 0;
  while (start <= s.size()) {
    size_t pos = s.find(sep, start);
    if (pos == std::string_view::npos) {
      parts.push_back(s.substr(start));
      break;
    }
    parts.push_back(s.substr(start, pos - start));
    start = pos + 1;
  }
  return parts;
}

}  // namespace

std::optional<Locale> Locale::Parse(std::string_view aTag) {
  std::string_view trimmed = TrimWhitespace(aTag);
  if (trimmed.empty()) {
    return std::nullopt;
  }

  // Не допускаем пустых подтегов ("en--US", "-en", "en-").
  auto raw_parts = SplitByChar(trimmed, '-');
  for (std::string_view part : raw_parts) {
    if (part.empty() || part.size() > 8) {
      return std::nullopt;
    }
    for (char c : part) {
      if (!IsAsciiAlnum(c)) {
        return std::nullopt;
      }
    }
  }

  Locale loc;
  size_t idx = 0;

  // 1. Язык (primary language): 2..3 буквы (ISO 639-1/2/3) или 4..8 букв (зарезервировано RFC 5646).
  {
    std::string_view lang = raw_parts[idx];
    if (lang.size() < 2 || lang.size() > 8) {
      return std::nullopt;
    }
    for (char c : lang) {
      if (!IsAsciiAlpha(c)) {
        return std::nullopt;
      }
    }
    loc.language = ToLowerAscii(lang);
    ++idx;
  }

  // 2. Необязательный скрипт (4 буквы) и/или регион (2 буквы или 3 цифры).
  if (idx < raw_parts.size() && raw_parts[idx].size() == 4) {
    std::string_view cand = raw_parts[idx];
    bool all_alpha = true;
    for (char c : cand) {
      if (!IsAsciiAlpha(c)) {
        all_alpha = false;
        break;
      }
    }
    if (all_alpha) {
      loc.script = ToTitleAscii(cand);
      ++idx;
    }
  }

  if (idx < raw_parts.size()) {
    std::string_view cand = raw_parts[idx];
    if (cand.size() == 2) {
      bool all_alpha = true;
      for (char c : cand) {
        if (!IsAsciiAlpha(c)) {
          all_alpha = false;
          break;
        }
      }
      if (all_alpha) {
        loc.region = ToUpperAscii(cand);
        ++idx;
      }
    } else if (cand.size() == 3) {
      bool all_digit = true;
      for (char c : cand) {
        if (!IsAsciiDigit(c)) {
          all_digit = false;
          break;
        }
      }
      if (all_digit) {
        loc.region = std::string(cand);
        ++idx;
      }
    }
  }

  // 3. Варианты (5..8 alnum или 4 символа, начинающиеся с цифры).
  while (idx < raw_parts.size()) {
    std::string_view cand = raw_parts[idx];
    if (cand.size() == 1) {
      // Начало расширения (синглтон) либо приватного тега.
      break;
    }
    const bool is_variant =
        (cand.size() >= 5 && cand.size() <= 8) ||
        (cand.size() == 4 && IsAsciiDigit(cand[0]));
    if (!is_variant) {
      break;
    }
    loc.variants.push_back(ToLowerAscii(cand));
    ++idx;
  }

  // 4. Расширения и приватные подтеги (сохраняем, канонизируя синглтоны в нижний регистр).
  if (idx < raw_parts.size()) {
    // Формат: синглтон (1 символ) + один или несколько подтегов 2..8 alnum.
    while (idx < raw_parts.size()) {
      std::string_view singleton = raw_parts[idx];
      if (singleton.size() != 1) {
        return std::nullopt;
      }
      loc.extensions.push_back(ToLowerAscii(singleton));
      ++idx;
      if (idx >= raw_parts.size()) {
        // Синглтон без продолжения недопустим по RFC 5646.
        return std::nullopt;
      }
      while (idx < raw_parts.size() && raw_parts[idx].size() >= 2) {
        loc.extensions.push_back(ToLowerAscii(raw_parts[idx]));
        ++idx;
      }
    }
  }

  // Канонизация вариантов: сортировка и удаление дубликатов.
  std::sort(loc.variants.begin(), loc.variants.end());
  loc.variants.erase(std::unique(loc.variants.begin(), loc.variants.end()),
                     loc.variants.end());

  return loc;
}

bool Locale::IsValid(std::string_view aTag) { return Parse(aTag).has_value(); }

std::optional<std::string> Locale::Canonicalize(std::string_view aTag) {
  auto parsed = Parse(aTag);
  if (!parsed.has_value()) {
    return std::nullopt;
  }
  return parsed->ToCanonicalString();
}

std::string Locale::ToCanonicalString() const {
  std::string out = language;
  if (!script.empty()) {
    out.push_back('-');
    out += script;
  }
  if (!region.empty()) {
    out.push_back('-');
    out += region;
  }
  for (const std::string& v : variants) {
    out.push_back('-');
    out += v;
  }
  for (const std::string& ext : extensions) {
    out.push_back('-');
    out += ext;
  }
  return out;
}

std::string Locale::BaseTag() const {
  std::string out = language;
  if (!script.empty()) {
    out.push_back('-');
    out += script;
  }
  if (!region.empty()) {
    out.push_back('-');
    out += region;
  }
  return out;
}

int Locale::MatchScore(const Locale& aDesired) const noexcept {
  if (language != aDesired.language) {
    return 0;
  }

  int score = 1;

  // Скрипт: если оба заданы и различаются, совпадения нет (напр. zh-Hans vs zh-Hant).
  if (!aDesired.script.empty() && !script.empty()) {
    if (script != aDesired.script) {
      return 0;
    }
    score += 2;
  } else if (!aDesired.script.empty() && script.empty()) {
    score += 1;
  } else if (aDesired.script.empty() && script.empty()) {
    score += 2;
  }

  // Регион: совпадающий регион > отсутствующий > другой регион (допустим как fallback).
  if (!aDesired.region.empty() && !region.empty()) {
    if (region == aDesired.region) {
      score += 2;
    }
  } else if (!aDesired.region.empty() && region.empty()) {
    score += 1;
  } else if (aDesired.region.empty() && region.empty()) {
    score += 2;
  }

  // Если у запрошенной локали есть варианты, все они должны присутствовать.
  if (!aDesired.variants.empty()) {
    for (const std::string& v : aDesired.variants) {
      if (std::find(variants.begin(), variants.end(), v) == variants.end()) {
        return 0;
      }
    }
    score += 1;
  }

  return score;
}

bool Locale::Matches(const Locale& aDesired) const noexcept {
  return MatchScore(aDesired) > 0;
}

bool Locale::operator==(const Locale& aOther) const noexcept {
  return language == aOther.language && script == aOther.script &&
         region == aOther.region && variants == aOther.variants &&
         extensions == aOther.extensions;
}

bool Locale::operator<(const Locale& aOther) const noexcept {
  return ToCanonicalString() < aOther.ToCanonicalString();
}

std::vector<Locale> NegotiateLanguages(const std::vector<Locale>& aRequested,
                                       const std::vector<Locale>& aAvailable,
                                       const std::optional<Locale>& aDefaultLocale) {
  std::vector<Locale> result;
  std::vector<bool> used(aAvailable.size(), false);

  auto add_unique = [&result](const Locale& loc) {
    if (std::find(result.begin(), result.end(), loc) == result.end()) {
      result.push_back(loc);
    }
  };

  for (const Locale& req : aRequested) {
    int best_score = 0;
    size_t best_idx = aAvailable.size();

    for (size_t i = 0; i < aAvailable.size(); ++i) {
      if (used[i]) {
        continue;
      }
      const int score = aAvailable[i].MatchScore(req);
      if (score > best_score) {
        best_score = score;
        best_idx = i;
      }
    }

    if (best_idx < aAvailable.size()) {
      used[best_idx] = true;
      add_unique(aAvailable[best_idx]);
    }
  }

  if (result.empty() && aDefaultLocale.has_value() && !aDefaultLocale->Empty()) {
    // Если дефолтная локаль присутствует среди доступных — выбираем её доступный вариант,
    // иначе добавляем саму дефолтную локаль.
    bool matched = false;
    for (size_t i = 0; i < aAvailable.size(); ++i) {
      if (aAvailable[i].MatchScore(*aDefaultLocale) > 0) {
        add_unique(aAvailable[i]);
        matched = true;
        break;
      }
    }
    if (!matched) {
      add_unique(*aDefaultLocale);
    }
  }

  return result;
}

std::vector<std::string> NegotiateLanguages(const std::vector<std::string>& aRequested,
                                            const std::vector<std::string>& aAvailable,
                                            std::string_view aDefaultLocale) {
  std::vector<Locale> req_locales;
  req_locales.reserve(aRequested.size());
  for (const std::string& tag : aRequested) {
    if (auto parsed = Locale::Parse(tag)) {
      req_locales.push_back(std::move(*parsed));
    }
  }

  std::vector<Locale> avail_locales;
  avail_locales.reserve(aAvailable.size());
  for (const std::string& tag : aAvailable) {
    if (auto parsed = Locale::Parse(tag)) {
      avail_locales.push_back(std::move(*parsed));
    }
  }

  std::optional<Locale> def_locale;
  if (!aDefaultLocale.empty()) {
    def_locale = Locale::Parse(aDefaultLocale);
  }

  auto matched = NegotiateLanguages(req_locales, avail_locales, def_locale);
  std::vector<std::string> out;
  out.reserve(matched.size());
  for (const Locale& loc : matched) {
    out.push_back(loc.ToCanonicalString());
  }
  return out;
}

std::vector<std::string> ParseAcceptLanguage(std::string_view aHeader) {
  struct WeightedTag {
    std::string tag;
    double q = 1.0;
    size_t order = 0;
  };

  std::vector<WeightedTag> items;
  size_t order = 0;

  for (std::string_view raw_piece : SplitByChar(aHeader, ',')) {
    std::string_view piece = TrimWhitespace(raw_piece);
    if (piece.empty()) {
      continue;
    }

    std::string_view tag_part = piece;
    double q = 1.0;

    size_t semi = piece.find(';');
    if (semi != std::string_view::npos) {
      tag_part = TrimWhitespace(piece.substr(0, semi));
      std::string_view params = TrimWhitespace(piece.substr(semi + 1));
      if (params.size() >= 2 && (params[0] == 'q' || params[0] == 'Q') && params[1] == '=') {
        std::string_view q_str = TrimWhitespace(params.substr(2));
        // Парсим десятичное число [0, 1] без локалезависимых функций.
        std::string q_tmp(q_str);
        char* endptr = nullptr;
        const double parsed = std::strtod(q_tmp.c_str(), &endptr);
        if (endptr != q_tmp.c_str()) {
          if (parsed <= 0.0) {
            q = 0.0;
          } else if (parsed > 1.0) {
            q = 1.0;
          } else {
            q = parsed;
          }
        }
      }
    }

    if (q <= 0.0) {
      continue;
    }
    tag_part = TrimWhitespace(tag_part);
    if (tag_part.empty()) {
      continue;
    }
    if (tag_part == "*") {
      items.push_back(WeightedTag{"*", q, order++});
      continue;
    }
    if (auto canon = Locale::Canonicalize(tag_part)) {
      items.push_back(WeightedTag{std::move(*canon), q, order++});
    }
  }

  // Стабильная сортировка: по убыванию q, при равенстве — по исходному порядку.
  std::stable_sort(items.begin(), items.end(),
                   [](const WeightedTag& a, const WeightedTag& b) {
                     if (a.q != b.q) {
                       return a.q > b.q;
                     }
                     return a.order < b.order;
                   });

  std::vector<std::string> tags;
  tags.reserve(items.size());
  for (const WeightedTag& item : items) {
    tags.push_back(std::move(item.tag));
  }
  return tags;
}

std::string NegotiateAcceptLanguage(std::string_view aAcceptLanguageHeader,
                                    const std::vector<std::string>& aAvailableTags,
                                    std::string_view aDefaultLocale) {
  auto requested = ParseAcceptLanguage(aAcceptLanguageHeader);
  std::vector<std::string> concrete_requested;
  bool has_wildcard = false;
  for (const std::string& t : requested) {
    if (t == "*") {
      has_wildcard = true;
    } else {
      concrete_requested.push_back(t);
    }
  }

  auto negotiated = NegotiateLanguages(concrete_requested, aAvailableTags, "");
  if (!negotiated.empty()) {
    return negotiated.front();
  }
  if (has_wildcard && !aAvailableTags.empty()) {
    if (auto canon = Locale::Canonicalize(aAvailableTags.front())) {
      return *canon;
    }
    return aAvailableTags.front();
  }
  if (!aDefaultLocale.empty()) {
    if (auto canon = Locale::Canonicalize(aDefaultLocale)) {
      return *canon;
    }
    return std::string(aDefaultLocale);
  }
  return {};
}

}  // namespace platform
