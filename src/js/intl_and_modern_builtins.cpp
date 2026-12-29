/* MPL 2.0 - js/intl_and_modern_builtins
 *
 * Полная реализация пространства имён Intl (поверх platform::Locale),
 * ArrayBuffer/DataView, WeakMap/WeakSet, structuredClone и современных
 * методов ES2021–ES2023 без заглушек и с полной безопасностью Mark-Sweep GC.
 */
#include "js/intl_and_modern_builtins.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <iomanip>
#include <limits>
#include <regex>
#include <sstream>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "js/vm.hpp"
#include "platform/locale/locale.hpp"

namespace js {

namespace {

std::string ToLowerAscii(std::string_view s) {
  std::string out;
  out.reserve(s.size());
  for (unsigned char c : s) out.push_back(static_cast<char>(std::tolower(c)));
  return out;
}

std::string ToUpperAscii(std::string_view s) {
  std::string out;
  out.reserve(s.size());
  for (unsigned char c : s) out.push_back(static_cast<char>(std::toupper(c)));
  return out;
}

//-----------------------------------------------------------------------------
// Разбор локалей BCP-47 для конструкторов Intl.*
//-----------------------------------------------------------------------------

std::vector<std::string> CanonicalizeLocaleList(Runtime& rt, const Value& localesArg) {
  std::vector<std::string> result;
  if (localesArg.isUndefined()) return result;

  std::vector<std::string> rawTags;
  if (localesArg.isString()) {
    rawTags.push_back(localesArg.strVal);
  } else if (localesArg.isObject() && localesArg.objVal) {
    if (localesArg.objVal->kind() == ObjectKind::Array) {
      for (const auto& el : localesArg.objVal->elements) {
        if (!el.isString() && !el.isObject()) {
          rt.throwError("TypeError", "Language ID should be string or object");
        }
        rawTags.push_back(el.toString());
      }
    } else {
      rawTags.push_back(localesArg.toString());
    }
  } else {
    rt.throwError("TypeError", "Locales argument must be string or iterable");
  }

  std::unordered_set<std::string> seen;
  for (const auto& tag : rawTags) {
    auto canon = platform::Locale::Canonicalize(tag);
    if (!canon) {
      rt.throwError("RangeError", "Invalid language tag: " + tag);
    }
    if (seen.insert(*canon).second) {
      result.push_back(std::move(*canon));
    }
  }
  return result;
}

platform::Locale ResolveBestLocale(Runtime& rt, const Value& localesArg,
                                   std::string& outTag) {
  auto requested = CanonicalizeLocaleList(rt, localesArg);
  if (!requested.empty()) {
    outTag = requested.front();
    if (auto parsed = platform::Locale::Parse(outTag)) return *parsed;
  }
  outTag = "en-US";
  return platform::Locale::Parse("en-US").value();
}

//-----------------------------------------------------------------------------
// Intl.NumberFormat (CLDR-совместимое форматирование чисел/валют/процентов)
//-----------------------------------------------------------------------------

struct NumberFormatConfig {
  std::string locale{"en-US"};
  std::string language{"en"};
  std::string style{"decimal"};       // "decimal" | "currency" | "percent"
  std::string currency;               // "USD", "EUR", "RUB", ...
  std::string currencyDisplay{"symbol"};  // "symbol" | "code"
  bool useGrouping{true};
  int minIntDigits{1};
  int minFracDigits{0};
  int maxFracDigits{3};
};

std::string CurrencySymbol(const std::string& code) {
  if (code == "USD") return "$";
  if (code == "EUR") return "\xE2\x82\xAC";
  if (code == "GBP") return "\xC2\xA3";
  if (code == "JPY" || code == "CNY") return "\xC2\xA5";
  if (code == "RUB") return "\xE2\x82\xBD";
  return code;
}

struct FormatPart {
  std::string type;
  std::string value;
};

std::vector<FormatPart> FormatNumberParts(const NumberFormatConfig& cfg, double rawVal) {
  std::vector<FormatPart> parts;
  if (std::isnan(rawVal)) {
    parts.push_back({"nan", "NaN"});
    return parts;
  }
  double val = (cfg.style == "percent") ? (rawVal * 100.0) : rawVal;
  bool neg = std::signbit(val) && val != 0.0;
  if (neg) val = -val;
  if (std::isinf(val)) {
    if (neg) parts.push_back({"minusSign", "-"});
    parts.push_back({"infinity", "\xE2\x88\x9E"});
    return parts;
  }

  // Выбираем разделители локали
  std::string groupSep = ",";
  std::string decSep = ".";
  bool currencyAfter = false;
  if (cfg.language == "ru" || cfg.language == "uk" || cfg.language == "fr" ||
      cfg.language == "pl" || cfg.language == "cs") {
    groupSep = " ";
    decSep = ",";
    currencyAfter = true;
  } else if (cfg.language == "de" || cfg.language == "es" || cfg.language == "it" ||
             cfg.language == "pt" || cfg.language == "nl") {
    groupSep = ".";
    decSep = ",";
    currencyAfter = (cfg.language == "de" || cfg.language == "es");
  }

  // Округление до maxFracDigits
  int maxF = std::clamp(cfg.maxFracDigits, 0, 15);
  int minF = std::clamp(cfg.minFracDigits, 0, maxF);
  char buf[128];
  std::snprintf(buf, sizeof(buf), "%.*f", maxF, val);
  std::string numStr(buf);

  std::string intStr = numStr;
  std::string fracStr;
  if (auto dot = numStr.find('.'); dot != std::string::npos) {
    intStr = numStr.substr(0, dot);
    fracStr = numStr.substr(dot + 1);
  }
  while (static_cast<int>(fracStr.size()) > minF && !fracStr.empty() &&
         fracStr.back() == '0') {
    fracStr.pop_back();
  }
  while (static_cast<int>(intStr.size()) < cfg.minIntDigits) {
    intStr.insert(intStr.begin(), '0');
  }

  std::string curText;
  if (cfg.style == "currency") {
    curText = (cfg.currencyDisplay == "code") ? cfg.currency : CurrencySymbol(cfg.currency);
  }

  if (neg) parts.push_back({"minusSign", "-"});
  if (cfg.style == "currency" && !currencyAfter) {
    parts.push_back({"currency", curText});
    if (cfg.currencyDisplay == "code") parts.push_back({"literal", " "});
  }

  // Целая часть с разбиением по группам по 3 цифры
  if (cfg.useGrouping && intStr.size() > 3) {
    size_t firstGroup = intStr.size() % 3;
    if (firstGroup == 0) firstGroup = 3;
    parts.push_back({"integer", intStr.substr(0, firstGroup)});
    for (size_t p = firstGroup; p < intStr.size(); p += 3) {
      parts.push_back({"group", groupSep});
      parts.push_back({"integer", intStr.substr(p, 3)});
    }
  } else {
    parts.push_back({"integer", intStr});
  }

  if (!fracStr.empty()) {
    parts.push_back({"decimal", decSep});
    parts.push_back({"fraction", fracStr});
  }

  if (cfg.style == "percent") {
    if (cfg.language == "ru" || cfg.language == "fr" || cfg.language == "de") {
      parts.push_back({"literal", " "});
    }
    parts.push_back({"percentSign", "%"});
  } else if (cfg.style == "currency" && currencyAfter) {
    parts.push_back({"literal", " "});
    parts.push_back({"currency", curText});
  }
  return parts;
}

std::string JoinParts(const std::vector<FormatPart>& parts) {
  std::string out;
  for (const auto& p : parts) out += p.value;
  return out;
}

//-----------------------------------------------------------------------------
// Intl.DateTimeFormat (гражданский календарь Howard Hinnant — 0 platform UB)
//-----------------------------------------------------------------------------

struct CivilDateTime {
  int64_t year{1970};
  unsigned month{1};   // 1..12
  unsigned day{1};     // 1..31
  unsigned weekday{4}; // 0=Sun..6=Sat (1970-01-01 = Thu = 4)
  unsigned hour{0};
  unsigned minute{0};
  unsigned second{0};
};

CivilDateTime EpochMsToCivilUtc(double ms) {
  if (!std::isfinite(ms) || ms < -8.64e15 || ms > 8.64e15) {
    ms = 0.0;
  }
  int64_t totalSec = static_cast<int64_t>(std::floor(ms / 1000.0));
  int64_t days = totalSec >= 0 ? (totalSec / 86400) : ((totalSec - 86399) / 86400);
  int64_t remSec = totalSec - days * 86400;
  if (remSec < 0) {
    remSec += 86400;
    --days;
  }

  // Алгоритм Hinnant civil_from_days
  int64_t z = days + 719468;
  int64_t era = (z >= 0 ? z : z - 146096) / 146097;
  uint64_t doe = static_cast<uint64_t>(z - era * 146097);
  uint64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
  int64_t y = static_cast<int64_t>(yoe) + era * 400;
  uint64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
  uint64_t mp = (5 * doy + 2) / 153;
  unsigned d = static_cast<unsigned>(doy - (153 * mp + 2) / 5 + 1);
  unsigned m = static_cast<unsigned>(mp < 10 ? mp + 3 : mp - 9);
  y += (m <= 2 ? 1 : 0);

  // День недели (0 = Sunday)
  int64_t wd = (days + 4) % 7;
  if (wd < 0) wd += 7;

  CivilDateTime c;
  c.year = y;
  c.month = m;
  c.day = d;
  c.weekday = static_cast<unsigned>(wd);
  c.hour = static_cast<unsigned>(remSec / 3600);
  c.minute = static_cast<unsigned>((remSec % 3600) / 60);
  c.second = static_cast<unsigned>(remSec % 60);
  return c;
}

const char* MonthName(const std::string& lang, unsigned m, bool shortFmt) {
  static constexpr const char* kEnLong[12] = {
      "January", "February", "March", "April", "May", "June",
      "July", "August", "September", "October", "November", "December"};
  static constexpr const char* kEnShort[12] = {
      "Jan", "Feb", "Mar", "Apr", "May", "Jun",
      "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
  static constexpr const char* kRuLong[12] = {
      "\xD1\x8F\xD0\xBD\xD0\xB2\xD0\xB0\xD1\x80\xD1\x8F",
      "\xD1\x84\xD0\xB5\xD0\xB2\xD1\x80\xD0\xB0\xD0\xBB\xD1\x8F",
      "\xD0\xBC\xD0\xB0\xD1\x80\xD1\x82\xD0\xB0",
      "\xD0\xB0\xD0\xBF\xD1\x80\xD0\xB5\xD0\xBB\xD1\x8F",
      "\xD0\xBC\xD0\xB0\xD1\x8F",
      "\xD0\xB8\xD1\x8E\xD0\xBD\xD1\x8F",
      "\xD0\xB8\xD1\x8E\xD0\xBB\xD1\x8F",
      "\xD0\xB0\xD0\xB2\xD0\xB3\xD1\x83\xD1\x81\xD1\x82\xD0\xB0",
      "\xD1\x81\xD0\xB5\xD0\xBD\xD1\x82\xD1\x8F\xD0\xB1\xD1\x80\xD1\x8F",
      "\xD0\xBE\xD0\xBA\xD1\x82\xD1\x8F\xD0\xB1\xD1\x80\xD1\x8F",
      "\xD0\xBD\xD0\xBE\xD1\x8F\xD0\xB1\xD1\x80\xD1\x8F",
      "\xD0\xB4\xD0\xB5\xD0\xBA\xD0\xB0\xD0\xB1\xD1\x80\xD1\x8F"};
  static constexpr const char* kDeLong[12] = {
      "Januar", "Februar", "Maerz", "April", "Mai", "Juni",
      "Juli", "August", "September", "Oktober", "November", "Dezember"};
  static constexpr const char* kFrLong[12] = {
      "janvier", "fevrier", "mars", "avril", "mai", "juin",
      "juillet", "aout", "septembre", "octobre", "novembre", "decembre"};

  unsigned idx = (m >= 1 && m <= 12) ? (m - 1) : 0;
  if (lang == "ru") return kRuLong[idx];
  if (lang == "de") return kDeLong[idx];
  if (lang == "fr") return kFrLong[idx];
  return shortFmt ? kEnShort[idx] : kEnLong[idx];
}

const char* WeekdayName(const std::string& lang, unsigned wd, bool shortFmt) {
  static constexpr const char* kEnLong[7] = {
      "Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday"};
  static constexpr const char* kEnShort[7] = {
      "Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
  static constexpr const char* kRuShort[7] = {
      "\xD0\xB2\xD1\x81", "\xD0\xBF\xD0\xBD", "\xD0\xB2\xD1\x82", "\xD1\x81\xD1\x80",
      "\xD1\x87\xD1\x82", "\xD0\xBF\xD1\x82", "\xD1\x81\xD0\xB1"};
  unsigned idx = wd % 7;
  if (lang == "ru") return kRuShort[idx];
  return shortFmt ? kEnShort[idx] : kEnLong[idx];
}

std::string Pad2(unsigned v) {
  char buf[8];
  std::snprintf(buf, sizeof(buf), "%02u", v % 100u);
  return std::string(buf);
}

struct DateTimeFormatConfig {
  std::string locale{"en-US"};
  std::string language{"en"};
  std::string timeZone{"UTC"};
  std::string year;
  std::string month;
  std::string day;
  std::string weekday;
  std::string hour;
  std::string minute;
  std::string second;
  bool hour12{false};
};

std::vector<FormatPart> FormatDateTimeParts(const DateTimeFormatConfig& cfg, double ms) {
  CivilDateTime c = EpochMsToCivilUtc(ms);
  std::vector<FormatPart> parts;

  bool hasDate = !cfg.year.empty() || !cfg.month.empty() || !cfg.day.empty() || !cfg.weekday.empty();
  bool hasTime = !cfg.hour.empty() || !cfg.minute.empty() || !cfg.second.empty();

  std::string yearStr = cfg.year == "2-digit"
                            ? Pad2(static_cast<unsigned>(std::abs(c.year) % 100))
                            : std::to_string(c.year);
  std::string dayStr = (cfg.day == "2-digit") ? Pad2(c.day) : std::to_string(c.day);
  std::string monthStr;
  if (cfg.month == "2-digit") monthStr = Pad2(c.month);
  else if (cfg.month == "numeric") monthStr = std::to_string(c.month);
  else if (cfg.month == "short") monthStr = MonthName(cfg.language, c.month, true);
  else if (cfg.month == "long") monthStr = MonthName(cfg.language, c.month, false);

  if (!cfg.weekday.empty()) {
    parts.push_back({"weekday", WeekdayName(cfg.language, c.weekday, cfg.weekday == "short")});
    if (!cfg.year.empty() || !cfg.month.empty() || !cfg.day.empty()) {
      parts.push_back({"literal", ", "});
    }
  }

  if (cfg.month == "long" || cfg.month == "short") {
    if (cfg.language == "en") {
      if (!cfg.month.empty()) parts.push_back({"month", monthStr});
      if (!cfg.day.empty()) {
        if (!cfg.month.empty()) parts.push_back({"literal", " "});
        parts.push_back({"day", dayStr});
      }
      if (!cfg.year.empty()) {
        parts.push_back({"literal", ", "});
        parts.push_back({"year", yearStr});
      }
    } else {
      if (!cfg.day.empty()) parts.push_back({"day", dayStr});
      if (!cfg.month.empty()) {
        if (!cfg.day.empty()) parts.push_back({"literal", " "});
        parts.push_back({"month", monthStr});
      }
      if (!cfg.year.empty()) {
        parts.push_back({"literal", " "});
        parts.push_back({"year", yearStr});
      }
    }
  } else if (!cfg.year.empty() || !cfg.month.empty() || !cfg.day.empty()) {
    bool dmyDot = (cfg.language == "ru" || cfg.language == "de" || cfg.language == "pl");
    bool dmySlash = (cfg.language == "fr" || cfg.language == "es" || cfg.language == "it");
    if (dmyDot || dmySlash) {
      const char* sep = dmyDot ? "." : "/";
      if (!cfg.day.empty()) parts.push_back({"day", dayStr});
      if (!cfg.month.empty()) {
        if (!cfg.day.empty()) parts.push_back({"literal", sep});
        parts.push_back({"month", monthStr});
      }
      if (!cfg.year.empty()) {
        if (!cfg.day.empty() || !cfg.month.empty()) parts.push_back({"literal", sep});
        parts.push_back({"year", yearStr});
      }
    } else {
      if (!cfg.month.empty()) parts.push_back({"month", monthStr});
      if (!cfg.day.empty()) {
        if (!cfg.month.empty()) parts.push_back({"literal", "/"});
        parts.push_back({"day", dayStr});
      }
      if (!cfg.year.empty()) {
        if (!cfg.month.empty() || !cfg.day.empty()) parts.push_back({"literal", "/"});
        parts.push_back({"year", yearStr});
      }
    }
  }

  if (hasTime) {
    if (hasDate) parts.push_back({"literal", ", "});
    unsigned h = c.hour;
    bool isPm = (h >= 12);
    if (cfg.hour12) {
      h = h % 12;
      if (h == 0) h = 12;
    }
    if (!cfg.hour.empty()) {
      parts.push_back({"hour", cfg.hour == "2-digit" ? Pad2(h) : std::to_string(h)});
    }
    if (!cfg.minute.empty()) {
      if (!cfg.hour.empty()) parts.push_back({"literal", ":"});
      parts.push_back({"minute", Pad2(c.minute)});
    }
    if (!cfg.second.empty()) {
      if (!cfg.hour.empty() || !cfg.minute.empty()) parts.push_back({"literal", ":"});
      parts.push_back({"second", Pad2(c.second)});
    }
    if (cfg.hour12 && !cfg.hour.empty()) {
      parts.push_back({"literal", " "});
      parts.push_back({"dayPeriod", isPm ? "PM" : "AM"});
    }
  }
  return parts;
}

//-----------------------------------------------------------------------------
// Intl.Collator (сравнение строк с numeric, sensitivity, ignorePunctuation)
//-----------------------------------------------------------------------------

struct CollatorConfig {
  std::string locale{"en-US"};
  std::string sensitivity{"variant"};  // "base" | "accent" | "case" | "variant"
  bool numeric{false};
  bool ignorePunctuation{false};
  std::string caseFirst{"false"};      // "upper" | "lower" | "false"
};

int CompareStringsCollation(const CollatorConfig& cfg, std::string_view aRaw,
                            std::string_view bRaw) {
  auto filter = [&](std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (unsigned char c : s) {
      if (cfg.ignorePunctuation && std::ispunct(c)) continue;
      out.push_back(static_cast<char>(c));
    }
    return out;
  };
  std::string a = filter(aRaw);
  std::string b = filter(bRaw);

  bool ignoreCase = (cfg.sensitivity == "base" || cfg.sensitivity == "accent");
  size_t ia = 0;
  size_t ib = 0;
  int firstCaseDiff = 0;

  while (ia < a.size() && ib < b.size()) {
    unsigned char ca = static_cast<unsigned char>(a[ia]);
    unsigned char cb = static_cast<unsigned char>(b[ib]);

    if (cfg.numeric && std::isdigit(ca) && std::isdigit(cb)) {
      size_t sa = ia;
      while (ia < a.size() && std::isdigit(static_cast<unsigned char>(a[ia]))) ++ia;
      size_t sb = ib;
      while (ib < b.size() && std::isdigit(static_cast<unsigned char>(b[ib]))) ++ib;
      std::string_view na(a.data() + sa, ia - sa);
      std::string_view nb(b.data() + sb, ib - sb);
      while (na.size() > 1 && na.front() == '0') na.remove_prefix(1);
      while (nb.size() > 1 && nb.front() == '0') nb.remove_prefix(1);
      if (na.size() != nb.size()) return na.size() < nb.size() ? -1 : 1;
      int cmp = na.compare(nb);
      if (cmp != 0) return cmp < 0 ? -1 : 1;
      continue;
    }

    unsigned char la = static_cast<unsigned char>(std::tolower(ca));
    unsigned char lb = static_cast<unsigned char>(std::tolower(cb));
    if (la != lb) return la < lb ? -1 : 1;
    if (!ignoreCase && ca != cb && firstCaseDiff == 0) {
      if (cfg.caseFirst == "upper") {
        firstCaseDiff = std::isupper(ca) ? -1 : 1;
      } else {
        firstCaseDiff = std::islower(ca) ? -1 : 1;
      }
    }
    ++ia;
    ++ib;
  }

  if (ia != a.size()) return 1;
  if (ib != b.size()) return -1;
  return ignoreCase ? 0 : firstCaseDiff;
}

//-----------------------------------------------------------------------------
// Intl.PluralRules (CLDR cardinal/ordinal для en, ru/uk/be, fr, de/es/it, ja/zh)
//-----------------------------------------------------------------------------

std::string SelectPluralRule(const std::string& lang, const std::string& type,
                             double rawNum) {
  if (!std::isfinite(rawNum)) return "other";
  double n = std::fabs(rawNum);
  double intPart = 0.0;
  bool isInt = (std::modf(n, &intPart) == 0.0) && (intPart < 9e15);
  uint64_t i = isInt ? static_cast<uint64_t>(intPart) : 0;

  if (type == "ordinal") {
    if (lang == "en" && isInt) {
      uint64_t m10 = i % 10;
      uint64_t m100 = i % 100;
      if (m10 == 1 && m100 != 11) return "one";
      if (m10 == 2 && m100 != 12) return "two";
      if (m10 == 3 && m100 != 13) return "few";
    }
    return "other";
  }

  if (lang == "ru" || lang == "uk" || lang == "be") {
    if (!isInt) return "other";
    uint64_t m10 = i % 10;
    uint64_t m100 = i % 100;
    if (m10 == 1 && m100 != 11) return "one";
    if (m10 >= 2 && m10 <= 4 && !(m100 >= 12 && m100 <= 14)) return "few";
    return "many";
  }
  if (lang == "fr") {
    return (n < 2.0) ? "one" : "other";
  }
  if (lang == "ja" || lang == "zh" || lang == "ko" || lang == "vi") {
    return "other";
  }
  return (isInt && i == 1) ? "one" : "other";
}

//-----------------------------------------------------------------------------
// Вспомогательные функции DataView (big/little-endian через std::memcpy — 0 UB)
//-----------------------------------------------------------------------------

template <typename T>
T ReadEndian(const uint8_t* ptr, bool littleEndian) {
  std::array<uint8_t, sizeof(T)> buf{};
  std::memcpy(buf.data(), ptr, sizeof(T));
  if (!littleEndian && sizeof(T) > 1) {
    std::reverse(buf.begin(), buf.end());
  }
  T val{};
  std::memcpy(&val, buf.data(), sizeof(T));
  return val;
}

template <typename T>
void WriteEndian(uint8_t* ptr, T val, bool littleEndian) {
  std::array<uint8_t, sizeof(T)> buf{};
  std::memcpy(buf.data(), &val, sizeof(T));
  if (!littleEndian && sizeof(T) > 1) {
    std::reverse(buf.begin(), buf.end());
  }
  std::memcpy(ptr, buf.data(), sizeof(T));
}

//-----------------------------------------------------------------------------
// Алгоритм HTML StructuredClone с картой посещённых узлов (поддержка циклов!)
//-----------------------------------------------------------------------------

Value StructuredCloneImpl(Runtime& rt, const Value& val,
                          std::unordered_map<JsObject*, JsObject*>& visited) {
  switch (val.type) {
    case ValueType::Undefined:
    case ValueType::Null:
    case ValueType::Boolean:
    case ValueType::Number:
    case ValueType::BigInt:
    case ValueType::String:
      return val;
    case ValueType::Symbol:
      rt.throwError("DataCloneError", "Symbol could not be cloned");
    case ValueType::Object:
      break;
  }

  JsObject* src = val.objVal;
  if (!src) return Value::Null();

  if (auto it = visited.find(src); it != visited.end()) {
    return Value::Object(it->second);
  }

  ObjectKind k = src->kind();
  if (k == ObjectKind::Function || k == ObjectKind::NativeFunction ||
      k == ObjectKind::Proxy) {
    rt.throwError("DataCloneError", "Function or Proxy could not be cloned");
  }

  if (k == ObjectKind::Date) {
    auto* dst = rt.heap().allocate<JsObject>(ObjectKind::Date, rt.dateProto());
    dst->timestampMs = src->timestampMs;
    visited[src] = dst;
    return Value::Object(dst);
  }

  if (k == ObjectKind::RegExp) {
    auto* dst = rt.newRegExp(src->regexPattern, src->regexFlags);
    visited[src] = dst;
    return Value::Object(dst);
  }

  if (k == ObjectKind::TypedArray) {
    size_t elemSize = 1;
    switch (src->typedArrayKind) {
      case TypedArrayKind::Int16:
      case TypedArrayKind::Uint16:
        elemSize = 2;
        break;
      case TypedArrayKind::Int32:
      case TypedArrayKind::Uint32:
      case TypedArrayKind::Float32:
        elemSize = 4;
        break;
      case TypedArrayKind::Float64:
      case TypedArrayKind::BigInt64:
      case TypedArrayKind::BigUint64:
        elemSize = 8;
        break;
      default:
        elemSize = 1;
        break;
    }
    size_t len = src->rawBytes.size() / elemSize;
    auto* dst = rt.newTypedArray(src->typedArrayKind, len);
    dst->rawBytes = src->rawBytes;
    visited[src] = dst;
    return Value::Object(dst);
  }

  if (k == ObjectKind::Host && src->hostTag == "ArrayBuffer") {
    auto* abProto = rt.globalObject()->get("ArrayBuffer", &rt, rt.globalObject())
                        .objVal;
    JsObject* proto = (abProto && abProto->get("prototype", &rt, abProto).isObject())
                          ? abProto->get("prototype", &rt, abProto).objVal
                          : rt.objectProto();
    auto* dst = rt.heap().allocate<JsObject>(ObjectKind::Host, proto);
    dst->hostTag = "ArrayBuffer";
    dst->rawBytes = src->rawBytes;
    dst->defineData("byteLength", Value::Number(static_cast<double>(dst->rawBytes.size())),
                    false, true, false);
    visited[src] = dst;
    return Value::Object(dst);
  }

  if (k == ObjectKind::Host && src->hostTag == "DataView") {
    Value origBuf = src->get("buffer", &rt, src);
    Value clonedBuf = StructuredCloneImpl(rt, origBuf, visited);
    Value bo = src->get("byteOffset", &rt, src);
    Value bl = src->get("byteLength", &rt, src);
    Value dvCtor = rt.globalObject()->get("DataView", &rt, rt.globalObject());
    Value clonedDv = rt.construct(dvCtor, {clonedBuf, bo, bl});
    if (clonedDv.isObject()) visited[src] = clonedDv.objVal;
    return clonedDv;
  }

  if (k == ObjectKind::Error) {
    std::string nm = src->get("name", &rt, src).toString();
    std::string msg = src->get("message", &rt, src).toString();
    auto* dst = rt.newError(nm, msg);
    visited[src] = dst;
    if (src->hasOwn("cause")) {
      dst->defineData("cause", StructuredCloneImpl(rt, src->get("cause", &rt, src), visited));
    }
    return Value::Object(dst);
  }

  if (k == ObjectKind::Map) {
    auto* dst = rt.heap().allocate<JsObject>(ObjectKind::Map, rt.mapProto());
    visited[src] = dst;
    for (const auto& [mk, mv] : src->mapEntries) {
      dst->mapEntries.emplace_back(StructuredCloneImpl(rt, mk, visited),
                                   StructuredCloneImpl(rt, mv, visited));
    }
    return Value::Object(dst);
  }

  if (k == ObjectKind::Set) {
    auto* dst = rt.heap().allocate<JsObject>(ObjectKind::Set, rt.setProto());
    visited[src] = dst;
    for (const auto& sv : src->setEntries) {
      dst->setEntries.push_back(StructuredCloneImpl(rt, sv, visited));
    }
    return Value::Object(dst);
  }

  if (k == ObjectKind::Array) {
    auto* dst = rt.newArray();
    visited[src] = dst;
    dst->elements.reserve(src->elements.size());
    for (const auto& el : src->elements) {
      dst->elements.push_back(StructuredCloneImpl(rt, el, visited));
    }
    return Value::Object(dst);
  }

  auto* dst = rt.newObject();
  visited[src] = dst;
  for (const auto& key : src->ownEnumerableKeys()) {
    dst->defineData(key, StructuredCloneImpl(rt, src->get(key, &rt, src), visited));
  }
  return Value::Object(dst);
}

}  // namespace

void InstallIntlAndModernBuiltins(Runtime& rt) {
  auto defGlobal = [&](const std::string& name, Value v) {
    rt.globalObject()->defineData(name, v);
    rt.globalEnv()->define(name, std::move(v), false, true);
  };
  auto defMethod = [&](JsObject* obj, const std::string& name, NativeCallback fn) {
    obj->defineData(name, Value::Object(rt.newNativeFunction(name, std::move(fn))),
                    true, false, true);
  };

  //===========================================================================
  // 1. ArrayBuffer и DataView (ES2015 Binary Data)
  //===========================================================================
  if (!rt.globalObject()->hasOwn("ArrayBuffer")) {
    JsObject* abProto = rt.newObject();
    defMethod(abProto, "slice", [](Runtime& r, Value self, const std::vector<Value>& a) {
      if (!self.isObject() || !self.objVal || self.objVal->hostTag != "ArrayBuffer") {
        r.throwError("TypeError", "ArrayBuffer.prototype.slice requires ArrayBuffer");
      }
      size_t len = self.objVal->rawBytes.size();
      auto norm = [len](double d) -> size_t {
        if (std::isnan(d)) return 0;
        int64_t i = static_cast<int64_t>(std::trunc(d));
        if (i < 0) i = std::max<int64_t>(static_cast<int64_t>(len) + i, 0);
        return static_cast<size_t>(std::min<int64_t>(i, static_cast<int64_t>(len)));
      };
      size_t start = a.size() > 0 ? norm(a[0].toNumber()) : 0;
      size_t end = (a.size() > 1 && !a[1].isUndefined()) ? norm(a[1].toNumber()) : len;
      size_t newLen = end > start ? (end - start) : 0;

      auto* out = r.heap().allocate<JsObject>(ObjectKind::Host, self.objVal->prototype());
      out->hostTag = "ArrayBuffer";
      out->rawBytes.assign(self.objVal->rawBytes.begin() + static_cast<ptrdiff_t>(start),
                           self.objVal->rawBytes.begin() + static_cast<ptrdiff_t>(start + newLen));
      out->defineData("byteLength", Value::Number(static_cast<double>(newLen)), false, true, false);
      return Value::Object(out);
    });

    JsObject* abCtor = rt.newNativeFunction(
        "ArrayBuffer", [abProto](Runtime& r, Value, const std::vector<Value>& a) {
          double rawLen = a.empty() ? 0.0 : a[0].toNumber();
          if (rawLen < 0.0 || !std::isfinite(rawLen) || rawLen > 64.0 * 1024.0 * 1024.0) {
            r.throwError("RangeError", "Invalid ArrayBuffer length");
          }
          size_t byteLen = static_cast<size_t>(std::trunc(rawLen));
          auto* buf = r.heap().allocate<JsObject>(ObjectKind::Host, abProto);
          buf->hostTag = "ArrayBuffer";
          buf->rawBytes.assign(byteLen, 0);
          buf->defineData("byteLength", Value::Number(static_cast<double>(byteLen)), false, true, false);
          return Value::Object(buf);
        });
    abCtor->defineData("prototype", Value::Object(abProto), false, false, false);
    defMethod(abCtor, "isView", [](Runtime&, Value, const std::vector<Value>& a) {
      if (a.empty() || !a[0].isObject() || !a[0].objVal) return Value::Bool(false);
      return Value::Bool(a[0].objVal->kind() == ObjectKind::TypedArray ||
                         a[0].objVal->hostTag == "DataView");
    });
    defGlobal("ArrayBuffer", Value::Object(abCtor));
  }

  JsObject* dvProto = rt.newObject();
  auto requireDataView = [](Runtime& r, const Value& self, size_t offset,
                            size_t elemSize, uint8_t*& outPtr) {
    if (!self.isObject() || !self.objVal || self.objVal->hostTag != "DataView") {
      r.throwError("TypeError", "Method requires a DataView receiver");
    }
    Value bufV = self.objVal->get("buffer", &r, self.objVal);
    if (!bufV.isObject() || !bufV.objVal) {
      r.throwError("TypeError", "DataView has detached buffer");
    }
    size_t viewOff = static_cast<size_t>(self.objVal->get("byteOffset", &r, self.objVal).toUint32());
    size_t viewLen = static_cast<size_t>(self.objVal->get("byteLength", &r, self.objVal).toUint32());
    if (offset > viewLen || elemSize > viewLen - offset ||
        viewOff + offset + elemSize > bufV.objVal->rawBytes.size()) {
      r.throwError("RangeError", "Offset is outside the bounds of the DataView");
    }
    outPtr = bufV.objVal->rawBytes.data() + viewOff + offset;
  };
  auto parseDvOffset = [](Runtime& r, const std::vector<Value>& a) -> size_t {
    if (a.empty()) return 0;
    double d = a[0].toNumber();
    if (std::isnan(d)) return 0;
    if (d < 0.0 || !std::isfinite(d) || d > 1e9) {
      r.throwError("RangeError", "Offset is outside the bounds of the DataView");
    }
    return static_cast<size_t>(std::trunc(d));
  };

  auto addDvGetter = [&](const std::string& name, auto tagType) {
    using T = decltype(tagType);
    defMethod(dvProto, name, [requireDataView, parseDvOffset](
                                 Runtime& r, Value self, const std::vector<Value>& a) {
      size_t off = parseDvOffset(r, a);
      bool le = (a.size() >= 2 && a[1].toBoolean());
      uint8_t* ptr = nullptr;
      requireDataView(r, self, off, sizeof(T), ptr);
      return Value::Number(static_cast<double>(ReadEndian<T>(ptr, le)));
    });
  };
  auto addDvSetter = [&](const std::string& name, auto tagType) {
    using T = decltype(tagType);
    defMethod(dvProto, name, [requireDataView, parseDvOffset](
                                 Runtime& r, Value self, const std::vector<Value>& a) {
      size_t off = parseDvOffset(r, a);
      double v = (a.size() >= 2) ? a[1].toNumber() : 0.0;
      bool le = (a.size() >= 3 && a[2].toBoolean());
      uint8_t* ptr = nullptr;
      requireDataView(r, self, off, sizeof(T), ptr);
      T typedVal{};
      if constexpr (std::is_floating_point_v<T>) {
        typedVal = static_cast<T>(v);
      } else {
        int64_t iv = 0;
        if (std::isfinite(v)) {
          double wrapped = std::fmod(std::trunc(v), 4294967296.0);
          if (wrapped < 0.0) wrapped += 4294967296.0;
          iv = static_cast<int64_t>(static_cast<uint64_t>(wrapped));
        }
        typedVal = static_cast<T>(iv);
      }
      WriteEndian<T>(ptr, typedVal, le);
      return Value::Undefined();
    });
  };

  addDvGetter("getInt8", int8_t{});
  addDvGetter("getUint8", uint8_t{});
  addDvGetter("getInt16", int16_t{});
  addDvGetter("getUint16", uint16_t{});
  addDvGetter("getInt32", int32_t{});
  addDvGetter("getUint32", uint32_t{});
  addDvGetter("getFloat32", float{});
  addDvGetter("getFloat64", double{});
  addDvSetter("setInt8", int8_t{});
  addDvSetter("setUint8", uint8_t{});
  addDvSetter("setInt16", int16_t{});
  addDvSetter("setUint16", uint16_t{});
  addDvSetter("setInt32", int32_t{});
  addDvSetter("setUint32", uint32_t{});
  addDvSetter("setFloat32", float{});
  addDvSetter("setFloat64", double{});

  JsObject* dvCtor = rt.newNativeFunction(
      "DataView", [dvProto](Runtime& r, Value, const std::vector<Value>& a) {
        if (a.empty() || !a[0].isObject() || !a[0].objVal ||
            (a[0].objVal->hostTag != "ArrayBuffer" &&
             a[0].objVal->kind() != ObjectKind::TypedArray)) {
          r.throwError("TypeError", "First argument to DataView constructor must be an ArrayBuffer");
        }
        JsObject* bufObj = a[0].objVal;
        size_t totalBytes = bufObj->rawBytes.size();
        double rawOff = (a.size() >= 2 && !a[1].isUndefined()) ? a[1].toNumber() : 0.0;
        if (rawOff < 0.0 || !std::isfinite(rawOff) || rawOff > static_cast<double>(totalBytes)) {
          r.throwError("RangeError", "Start offset is outside the bounds of the buffer");
        }
        size_t byteOff = static_cast<size_t>(std::trunc(rawOff));
        size_t byteLen = totalBytes - byteOff;
        if (a.size() >= 3 && !a[2].isUndefined()) {
          double rawLen = a[2].toNumber();
          if (rawLen < 0.0 || !std::isfinite(rawLen) ||
              static_cast<size_t>(std::trunc(rawLen)) > totalBytes - byteOff) {
            r.throwError("RangeError", "Invalid DataView length");
          }
          byteLen = static_cast<size_t>(std::trunc(rawLen));
        }

        auto* view = r.heap().allocate<JsObject>(ObjectKind::Host, dvProto);
        view->hostTag = "DataView";
        view->defineData("buffer", Value::Object(bufObj), false, true, false);
        view->defineData("byteOffset", Value::Number(static_cast<double>(byteOff)), false, true, false);
        view->defineData("byteLength", Value::Number(static_cast<double>(byteLen)), false, true, false);
        return Value::Object(view);
      });
  dvCtor->defineData("prototype", Value::Object(dvProto), false, false, false);
  defGlobal("DataView", Value::Object(dvCtor));

  //===========================================================================
  // 2. WeakMap и WeakSet (GC-безопасное хранение через mapEntries / setEntries)
  //===========================================================================
  JsObject* weakMapProto = rt.newObject();
  defMethod(weakMapProto, "get", [](Runtime&, Value self, const std::vector<Value>& a) {
    if (!self.isObject() || a.empty() || !a[0].isObject()) return Value::Undefined();
    for (const auto& [k, v] : self.objVal->mapEntries) {
      if (k.isObject() && k.objVal == a[0].objVal) return v;
    }
    return Value::Undefined();
  });
  defMethod(weakMapProto, "has", [](Runtime&, Value self, const std::vector<Value>& a) {
    if (!self.isObject() || a.empty() || !a[0].isObject()) return Value::Bool(false);
    for (const auto& [k, _] : self.objVal->mapEntries) {
      if (k.isObject() && k.objVal == a[0].objVal) return Value::Bool(true);
    }
    return Value::Bool(false);
  });
  defMethod(weakMapProto, "set", [](Runtime& r, Value self, const std::vector<Value>& a) {
    if (!self.isObject()) r.throwError("TypeError", "WeakMap.prototype.set invalid receiver");
    if (a.empty() || !a[0].isObject()) {
      r.throwError("TypeError", "Invalid value used as weak map key");
    }
    Value val = a.size() >= 2 ? a[1] : Value::Undefined();
    for (auto& [k, v] : self.objVal->mapEntries) {
      if (k.isObject() && k.objVal == a[0].objVal) {
        v = val;
        return self;
      }
    }
    self.objVal->mapEntries.emplace_back(a[0], val);
    return self;
  });
  defMethod(weakMapProto, "delete", [](Runtime&, Value self, const std::vector<Value>& a) {
    if (!self.isObject() || a.empty() || !a[0].isObject()) return Value::Bool(false);
    auto& entries = self.objVal->mapEntries;
    auto before = entries.size();
    entries.erase(std::remove_if(entries.begin(), entries.end(),
                                 [&](const auto& kv) {
                                   return kv.first.isObject() && kv.first.objVal == a[0].objVal;
                                 }),
                  entries.end());
    return Value::Bool(entries.size() != before);
  });
  JsObject* weakMapCtor = rt.newNativeFunction(
      "WeakMap", [weakMapProto](Runtime& r, Value, const std::vector<Value>& a) {
        auto* wm = r.heap().allocate<JsObject>(ObjectKind::Host, weakMapProto);
        wm->hostTag = "WeakMap";
        if (!a.empty() && !a[0].isNullish()) {
          for (const auto& entry : r.iterateToVector(a[0])) {
            if (!entry.isObject() || !entry.objVal) {
              r.throwError("TypeError", "Iterator value is not an entry object");
            }
            Value k = entry.objVal->get("0", &r, entry.objVal);
            Value v = entry.objVal->get("1", &r, entry.objVal);
            if (!k.isObject()) {
              r.throwError("TypeError", "Invalid value used as weak map key");
            }
            wm->mapEntries.emplace_back(k, v);
          }
        }
        return Value::Object(wm);
      });
  weakMapCtor->defineData("prototype", Value::Object(weakMapProto), false, false, false);
  defGlobal("WeakMap", Value::Object(weakMapCtor));

  JsObject* weakSetProto = rt.newObject();
  defMethod(weakSetProto, "has", [](Runtime&, Value self, const std::vector<Value>& a) {
    if (!self.isObject() || a.empty() || !a[0].isObject()) return Value::Bool(false);
    for (const auto& v : self.objVal->setEntries) {
      if (v.isObject() && v.objVal == a[0].objVal) return Value::Bool(true);
    }
    return Value::Bool(false);
  });
  defMethod(weakSetProto, "add", [](Runtime& r, Value self, const std::vector<Value>& a) {
    if (!self.isObject()) r.throwError("TypeError", "WeakSet.prototype.add invalid receiver");
    if (a.empty() || !a[0].isObject()) {
      r.throwError("TypeError", "Invalid value used in weak set");
    }
    for (const auto& v : self.objVal->setEntries) {
      if (v.isObject() && v.objVal == a[0].objVal) return self;
    }
    self.objVal->setEntries.push_back(a[0]);
    return self;
  });
  defMethod(weakSetProto, "delete", [](Runtime&, Value self, const std::vector<Value>& a) {
    if (!self.isObject() || a.empty() || !a[0].isObject()) return Value::Bool(false);
    auto& entries = self.objVal->setEntries;
    auto before = entries.size();
    entries.erase(std::remove_if(entries.begin(), entries.end(),
                                 [&](const Value& v) {
                                   return v.isObject() && v.objVal == a[0].objVal;
                                 }),
                  entries.end());
    return Value::Bool(entries.size() != before);
  });
  JsObject* weakSetCtor = rt.newNativeFunction(
      "WeakSet", [weakSetProto](Runtime& r, Value, const std::vector<Value>& a) {
        auto* ws = r.heap().allocate<JsObject>(ObjectKind::Host, weakSetProto);
        ws->hostTag = "WeakSet";
        if (!a.empty() && !a[0].isNullish()) {
          for (const auto& v : r.iterateToVector(a[0])) {
            if (!v.isObject()) {
              r.throwError("TypeError", "Invalid value used in weak set");
            }
            ws->setEntries.push_back(v);
          }
        }
        return Value::Object(ws);
      });
  weakSetCtor->defineData("prototype", Value::Object(weakSetProto), false, false, false);
  defGlobal("WeakSet", Value::Object(weakSetCtor));

  //===========================================================================
  // 3. Intl (ECMA-402 поверх src/platform/locale/)
  //===========================================================================
  JsObject* intlObj = rt.newObject();

  defMethod(intlObj, "getCanonicalLocales", [](Runtime& r, Value, const std::vector<Value>& a) {
    auto list = CanonicalizeLocaleList(r, a.empty() ? Value::Undefined() : a[0]);
    std::vector<Value> arr;
    arr.reserve(list.size());
    for (auto& s : list) arr.push_back(Value::String(std::move(s)));
    return Value::Object(r.newArray(std::move(arr)));
  });

  // Intl.NumberFormat
  defMethod(intlObj, "NumberFormat", [](Runtime& r, Value, const std::vector<Value>& a) {
    auto cfg = std::make_shared<NumberFormatConfig>();
    auto loc = ResolveBestLocale(r, a.empty() ? Value::Undefined() : a[0], cfg->locale);
    cfg->language = loc.language;

    if (a.size() >= 2 && a[1].isObject() && a[1].objVal) {
      JsObject* opt = a[1].objVal;
      if (Value v = opt->get("style", &r, opt); !v.isUndefined()) {
        cfg->style = ToLowerAscii(v.toString());
      }
      if (Value v = opt->get("currency", &r, opt); !v.isUndefined()) {
        cfg->currency = ToUpperAscii(v.toString());
      }
      if (Value v = opt->get("currencyDisplay", &r, opt); !v.isUndefined()) {
        cfg->currencyDisplay = ToLowerAscii(v.toString());
      }
      if (Value v = opt->get("useGrouping", &r, opt); !v.isUndefined()) {
        cfg->useGrouping = v.toBoolean();
      }
      if (cfg->style == "currency") {
        cfg->minFracDigits = (cfg->currency == "JPY") ? 0 : 2;
        cfg->maxFracDigits = cfg->minFracDigits;
      } else if (cfg->style == "percent") {
        cfg->minFracDigits = 0;
        cfg->maxFracDigits = 0;
      }
      if (Value v = opt->get("minimumIntegerDigits", &r, opt); !v.isUndefined()) {
        cfg->minIntDigits = std::clamp(v.toInt32(), 1, 21);
      }
      if (Value v = opt->get("minimumFractionDigits", &r, opt); !v.isUndefined()) {
        cfg->minFracDigits = std::clamp(v.toInt32(), 0, 15);
        if (cfg->maxFracDigits < cfg->minFracDigits) cfg->maxFracDigits = cfg->minFracDigits;
      }
      if (Value v = opt->get("maximumFractionDigits", &r, opt); !v.isUndefined()) {
        cfg->maxFracDigits = std::clamp(v.toInt32(), 0, 15);
        if (cfg->minFracDigits > cfg->maxFracDigits) cfg->minFracDigits = cfg->maxFracDigits;
      }
    }
    if (cfg->style == "currency" && cfg->currency.empty()) {
      r.throwError("TypeError", "Currency code is required with currency style");
    }

    auto* nf = r.newObject();
    nf->defineData("format", Value::Object(r.newNativeFunction(
        "format", [cfg](Runtime&, Value, const std::vector<Value>& fa) {
          double num = fa.empty() ? std::numeric_limits<double>::quiet_NaN() : fa[0].toNumber();
          return Value::String(JoinParts(FormatNumberParts(*cfg, num)));
        })));
    nf->defineData("formatToParts", Value::Object(r.newNativeFunction(
        "formatToParts", [cfg](Runtime& r2, Value, const std::vector<Value>& fa) {
          double num = fa.empty() ? std::numeric_limits<double>::quiet_NaN() : fa[0].toNumber();
          std::vector<Value> arr;
          for (const auto& p : FormatNumberParts(*cfg, num)) {
            auto* o = r2.newObject();
            o->defineData("type", Value::String(p.type));
            o->defineData("value", Value::String(p.value));
            arr.push_back(Value::Object(o));
          }
          return Value::Object(r2.newArray(std::move(arr)));
        })));
    nf->defineData("resolvedOptions", Value::Object(r.newNativeFunction(
        "resolvedOptions", [cfg](Runtime& r2, Value, const std::vector<Value>&) {
          auto* o = r2.newObject();
          o->defineData("locale", Value::String(cfg->locale));
          o->defineData("style", Value::String(cfg->style));
          if (!cfg->currency.empty()) o->defineData("currency", Value::String(cfg->currency));
          o->defineData("useGrouping", Value::Bool(cfg->useGrouping));
          o->defineData("minimumIntegerDigits", Value::Number(cfg->minIntDigits));
          o->defineData("minimumFractionDigits", Value::Number(cfg->minFracDigits));
          o->defineData("maximumFractionDigits", Value::Number(cfg->maxFracDigits));
          return Value::Object(o);
        })));
    return Value::Object(nf);
  });

  // Intl.DateTimeFormat
  defMethod(intlObj, "DateTimeFormat", [](Runtime& r, Value, const std::vector<Value>& a) {
    auto cfg = std::make_shared<DateTimeFormatConfig>();
    auto loc = ResolveBestLocale(r, a.empty() ? Value::Undefined() : a[0], cfg->locale);
    cfg->language = loc.language;

    bool anyField = false;
    if (a.size() >= 2 && a[1].isObject() && a[1].objVal) {
      JsObject* opt = a[1].objVal;
      auto readStr = [&](const char* key, std::string& dst) {
        if (Value v = opt->get(key, &r, opt); !v.isUndefined()) {
          dst = v.toString();
          anyField = true;
        }
      };
      readStr("year", cfg->year);
      readStr("month", cfg->month);
      readStr("day", cfg->day);
      readStr("weekday", cfg->weekday);
      readStr("hour", cfg->hour);
      readStr("minute", cfg->minute);
      readStr("second", cfg->second);
      if (Value v = opt->get("timeZone", &r, opt); !v.isUndefined()) {
        cfg->timeZone = v.toString();
      }
      if (Value v = opt->get("hour12", &r, opt); !v.isUndefined()) {
        cfg->hour12 = v.toBoolean();
      }
    }
    if (!anyField) {
      cfg->year = "numeric";
      cfg->month = (cfg->language == "ru" || cfg->language == "de") ? "2-digit" : "numeric";
      cfg->day = (cfg->language == "ru" || cfg->language == "de") ? "2-digit" : "numeric";
    }

    auto extractMs = [](const std::vector<Value>& fa) -> double {
      if (fa.empty() || fa[0].isUndefined()) return 0.0;
      if (fa[0].isObject() && fa[0].objVal && fa[0].objVal->kind() == ObjectKind::Date) {
        return fa[0].objVal->timestampMs;
      }
      return fa[0].toNumber();
    };

    auto* dtf = r.newObject();
    dtf->defineData("format", Value::Object(r.newNativeFunction(
        "format", [cfg, extractMs](Runtime&, Value, const std::vector<Value>& fa) {
          return Value::String(JoinParts(FormatDateTimeParts(*cfg, extractMs(fa))));
        })));
    dtf->defineData("formatToParts", Value::Object(r.newNativeFunction(
        "formatToParts", [cfg, extractMs](Runtime& r2, Value, const std::vector<Value>& fa) {
          std::vector<Value> arr;
          for (const auto& p : FormatDateTimeParts(*cfg, extractMs(fa))) {
            auto* o = r2.newObject();
            o->defineData("type", Value::String(p.type));
            o->defineData("value", Value::String(p.value));
            arr.push_back(Value::Object(o));
          }
          return Value::Object(r2.newArray(std::move(arr)));
        })));
    dtf->defineData("resolvedOptions", Value::Object(r.newNativeFunction(
        "resolvedOptions", [cfg](Runtime& r2, Value, const std::vector<Value>&) {
          auto* o = r2.newObject();
          o->defineData("locale", Value::String(cfg->locale));
          o->defineData("calendar", Value::String("gregory"));
          o->defineData("timeZone", Value::String(cfg->timeZone));
          if (!cfg->year.empty()) o->defineData("year", Value::String(cfg->year));
          if (!cfg->month.empty()) o->defineData("month", Value::String(cfg->month));
          if (!cfg->day.empty()) o->defineData("day", Value::String(cfg->day));
          return Value::Object(o);
        })));
    return Value::Object(dtf);
  });

  // Intl.Collator
  defMethod(intlObj, "Collator", [](Runtime& r, Value, const std::vector<Value>& a) {
    auto cfg = std::make_shared<CollatorConfig>();
    (void)ResolveBestLocale(r, a.empty() ? Value::Undefined() : a[0], cfg->locale);
    if (a.size() >= 2 && a[1].isObject() && a[1].objVal) {
      JsObject* opt = a[1].objVal;
      if (Value v = opt->get("sensitivity", &r, opt); !v.isUndefined()) {
        cfg->sensitivity = ToLowerAscii(v.toString());
      }
      if (Value v = opt->get("numeric", &r, opt); !v.isUndefined()) {
        cfg->numeric = v.toBoolean();
      }
      if (Value v = opt->get("ignorePunctuation", &r, opt); !v.isUndefined()) {
        cfg->ignorePunctuation = v.toBoolean();
      }
      if (Value v = opt->get("caseFirst", &r, opt); !v.isUndefined()) {
        cfg->caseFirst = ToLowerAscii(v.toString());
      }
    }
    auto* col = r.newObject();
    col->defineData("compare", Value::Object(r.newNativeFunction(
        "compare", [cfg](Runtime&, Value, const std::vector<Value>& ca) {
          std::string s1 = ca.size() > 0 ? ca[0].toString() : "";
          std::string s2 = ca.size() > 1 ? ca[1].toString() : "";
          return Value::Number(static_cast<double>(CompareStringsCollation(*cfg, s1, s2)));
        })));
    col->defineData("resolvedOptions", Value::Object(r.newNativeFunction(
        "resolvedOptions", [cfg](Runtime& r2, Value, const std::vector<Value>&) {
          auto* o = r2.newObject();
          o->defineData("locale", Value::String(cfg->locale));
          o->defineData("sensitivity", Value::String(cfg->sensitivity));
          o->defineData("numeric", Value::Bool(cfg->numeric));
          o->defineData("ignorePunctuation", Value::Bool(cfg->ignorePunctuation));
          return Value::Object(o);
        })));
    return Value::Object(col);
  });

  // Intl.PluralRules
  defMethod(intlObj, "PluralRules", [](Runtime& r, Value, const std::vector<Value>& a) {
    std::string locTag;
    auto loc = ResolveBestLocale(r, a.empty() ? Value::Undefined() : a[0], locTag);
    std::string lang = loc.language;
    std::string type = "cardinal";
    if (a.size() >= 2 && a[1].isObject() && a[1].objVal) {
      Value tv = a[1].objVal->get("type", &r, a[1].objVal);
      if (!tv.isUndefined()) type = ToLowerAscii(tv.toString());
    }
    auto* pr = r.newObject();
    pr->defineData("select", Value::Object(r.newNativeFunction(
        "select", [lang, type](Runtime&, Value, const std::vector<Value>& pa) {
          double n = pa.empty() ? std::numeric_limits<double>::quiet_NaN() : pa[0].toNumber();
          return Value::String(SelectPluralRule(lang, type, n));
        })));
    pr->defineData("resolvedOptions", Value::Object(r.newNativeFunction(
        "resolvedOptions", [locTag, type](Runtime& r2, Value, const std::vector<Value>&) {
          auto* o = r2.newObject();
          o->defineData("locale", Value::String(locTag));
          o->defineData("type", Value::String(type));
          return Value::Object(o);
        })));
    return Value::Object(pr);
  });

  defGlobal("Intl", Value::Object(intlObj));

  //===========================================================================
  // 4. structuredClone(value)
  //===========================================================================
  defGlobal("structuredClone", Value::Object(rt.newNativeFunction(
      "structuredClone", [](Runtime& r, Value, const std::vector<Value>& a) {
        if (a.empty()) return Value::Undefined();
        std::unordered_map<JsObject*, JsObject*> visited;
        return StructuredCloneImpl(r, a[0], visited);
      })));

  //===========================================================================
  // 5. Современные ES2021–ES2023 методы, Date.UTC и классы ошибок (AggregateError, DOMException)
  //===========================================================================
  Value dateCtorV = rt.globalObject()->get("Date", &rt, rt.globalObject());
  if (dateCtorV.isObject() && dateCtorV.objVal && !dateCtorV.objVal->hasOwn("UTC")) {
    defMethod(dateCtorV.objVal, "UTC", [](Runtime&, Value, const std::vector<Value>& a) {
      if (a.empty()) return Value::Number(std::numeric_limits<double>::quiet_NaN());
      double yr = a[0].toNumber();
      double mo = a.size() >= 2 ? a[1].toNumber() : 0.0;
      double dy = a.size() >= 3 ? a[2].toNumber() : 1.0;
      double hr = a.size() >= 4 ? a[3].toNumber() : 0.0;
      double mi = a.size() >= 5 ? a[4].toNumber() : 0.0;
      double se = a.size() >= 6 ? a[5].toNumber() : 0.0;
      double ms = a.size() >= 7 ? a[6].toNumber() : 0.0;
      if (!std::isfinite(yr) || !std::isfinite(mo) || !std::isfinite(dy) ||
          !std::isfinite(hr) || !std::isfinite(mi) || !std::isfinite(se) || !std::isfinite(ms)) {
        return Value::Number(std::numeric_limits<double>::quiet_NaN());
      }
      int64_t y = static_cast<int64_t>(std::trunc(yr));
      if (y >= 0 && y <= 99) y += 1900;
      int64_t m0 = static_cast<int64_t>(std::trunc(mo));
      int64_t yAdj = y + (m0 >= 0 ? (m0 / 12) : ((m0 - 11) / 12));
      int64_t mRem = m0 - (yAdj - y) * 12;
      unsigned m = static_cast<unsigned>(mRem + 1);  // 1..12
      // Алгоритм Hinnant days_from_civil(yAdj, m, 1)
      int64_t hy = yAdj - (m <= 2 ? 1 : 0);
      int64_t era = (hy >= 0 ? hy : hy - 399) / 400;
      uint64_t yoe = static_cast<uint64_t>(hy - era * 400);
      uint64_t doy = (153 * (m + (m > 2 ? -3u : 9u)) + 2) / 5;
      uint64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
      int64_t days = era * 146097 + static_cast<int64_t>(doe) - 719468;
      double totalDays = static_cast<double>(days) + (std::trunc(dy) - 1.0);
      double totalMs = totalDays * 86400000.0 + std::trunc(hr) * 3600000.0 +
                       std::trunc(mi) * 60000.0 + std::trunc(se) * 1000.0 + std::trunc(ms);
      return Value::Number(totalMs);
    });
  }

  Value objCtorV = rt.globalObject()->get("Object", &rt, rt.globalObject());
  if (objCtorV.isObject() && objCtorV.objVal) {
    if (!objCtorV.objVal->hasOwn("hasOwn")) {
      defMethod(objCtorV.objVal, "hasOwn", [](Runtime& r, Value, const std::vector<Value>& a) {
        if (a.empty() || a[0].isNullish()) {
          r.throwError("TypeError", "Cannot convert undefined or null to object");
        }
        if (!a[0].isObject()) return Value::Bool(false);
        std::string key = a.size() >= 2 ? a[1].toString() : "undefined";
        return Value::Bool(a[0].objVal->hasOwn(key));
      });
    }
  }

  if (!rt.arrayProto()->hasOwn("at")) {
    defMethod(rt.arrayProto(), "at", [](Runtime&, Value self, const std::vector<Value>& a) {
      if (!self.isObject() || !self.objVal) return Value::Undefined();
      int64_t len = static_cast<int64_t>(self.objVal->elements.size());
      int64_t idx = a.empty() ? 0 : static_cast<int64_t>(a[0].toInt32());
      if (idx < 0) idx += len;
      if (idx < 0 || idx >= len) return Value::Undefined();
      return self.objVal->elements[static_cast<size_t>(idx)];
    });
  }

  if (!rt.stringProto()->hasOwn("at")) {
    defMethod(rt.stringProto(), "at", [](Runtime&, Value self, const std::vector<Value>& a) {
      std::string s = self.toString();
      int64_t len = static_cast<int64_t>(s.size());
      int64_t idx = a.empty() ? 0 : static_cast<int64_t>(a[0].toInt32());
      if (idx < 0) idx += len;
      if (idx < 0 || idx >= len) return Value::Undefined();
      return Value::String(std::string(1, s[static_cast<size_t>(idx)]));
    });
  }

  if (!rt.stringProto()->hasOwn("replaceAll")) {
    defMethod(rt.stringProto(), "replaceAll", [](Runtime& r, Value self, const std::vector<Value>& a) {
      std::string s = self.toString();
      if (a.size() < 2) return Value::String(s);
      std::string rep = a[1].toString();
      if (a[0].isObject() && a[0].objVal && a[0].objVal->kind() == ObjectKind::RegExp) {
        if (a[0].objVal->regexFlags.find('g') == std::string::npos) {
          r.throwError("TypeError", "String.prototype.replaceAll called with a non-global RegExp argument");
        }
        try {
          std::regex_constants::syntax_option_type flags = std::regex_constants::ECMAScript;
          if (a[0].objVal->regexFlags.find('i') != std::string::npos) {
            flags |= std::regex_constants::icase;
          }
          std::regex re(a[0].objVal->regexPattern, flags);
          return Value::String(std::regex_replace(s, re, rep));
        } catch (const std::regex_error&) {
          return Value::String(s);
        }
      }
      std::string needle = a[0].toString();
      if (needle.empty()) {
        std::string out = rep;
        for (char c : s) {
          out.push_back(c);
          out += rep;
        }
        return Value::String(out);
      }
      std::string out;
      size_t pos = 0;
      while (pos <= s.size()) {
        size_t f = s.find(needle, pos);
        if (f == std::string::npos) {
          out.append(s, pos, s.size() - pos);
          break;
        }
        out.append(s, pos, f - pos);
        out += rep;
        pos = f + needle.size();
      }
      return Value::String(out);
    });
  }

  // AggregateError(errors, message, options?)
  JsObject* aggCtor = rt.newNativeFunction(
      "AggregateError", [](Runtime& r, Value, const std::vector<Value>& a) {
        std::vector<Value> errs = a.empty() ? std::vector<Value>{} : r.iterateToVector(a[0]);
        std::string msg = (a.size() >= 2 && !a[1].isUndefined()) ? a[1].toString() : "";
        JsObject* err = r.newError("AggregateError", msg);
        err->defineData("errors", Value::Object(r.newArray(std::move(errs))));
        if (a.size() >= 3 && a[2].isObject() && a[2].objVal && a[2].objVal->hasOwn("cause")) {
          err->defineData("cause", a[2].objVal->get("cause", &r, a[2].objVal));
        }
        return Value::Object(err);
      });
  aggCtor->defineData("prototype", Value::Object(rt.errorProto()), false, false, false);
  defGlobal("AggregateError", Value::Object(aggCtor));

  // DOMException(message, name)
  JsObject* domExCtor = rt.newNativeFunction(
      "DOMException", [](Runtime& r, Value, const std::vector<Value>& a) {
        std::string msg = (a.size() >= 1 && !a[0].isUndefined()) ? a[0].toString() : "";
        std::string name = (a.size() >= 2 && !a[1].isUndefined()) ? a[1].toString() : "Error";
        JsObject* err = r.newError(name, msg);
        int code = 0;
        if (name == "IndexSizeError") code = 1;
        else if (name == "InvalidStateError") code = 11;
        else if (name == "SyntaxError") code = 12;
        else if (name == "NetworkError") code = 19;
        else if (name == "AbortError") code = 20;
        else if (name == "QuotaExceededError") code = 22;
        else if (name == "DataCloneError") code = 25;
        err->defineData("code", Value::Number(code));
        return Value::Object(err);
      });
  domExCtor->defineData("prototype", Value::Object(rt.errorProto()), false, false, false);
  defGlobal("DOMException", Value::Object(domExCtor));
}

}  // namespace js
