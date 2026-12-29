/* MPL 2.0 - network/url
 *
 * Реализация RFC 3492 Punycode и UTS #46 IDNA (DomainToAscii / DomainToUnicode
 * / DomainToDisplay / RecoverKeywordFromPunycode), согласованная с
 * netwerk/base/idna_glue/src/lib.rs.
 */

#include "network/url/idna.hpp"

#include <algorithm>
#include <array>
#include <limits>
#include <utility>

namespace network::url {
namespace {

// Параметры bootstring из RFC 3492, раздел 5.
constexpr uint32_t kBase = 36u;
constexpr uint32_t kTMin = 1u;
constexpr uint32_t kTMax = 26u;
constexpr uint32_t kSkew = 38u;
constexpr uint32_t kDamp = 700u;
constexpr uint32_t kInitialBias = 72u;
constexpr uint32_t kInitialN = 0x80u;
constexpr char kDelimiter = '-';
constexpr uint64_t kMaxInt = 0x7FFFFFFFULL;

// Пределы длины метки и домена (RFC 1035 / WHATWG URL).
constexpr size_t kMaxLabelLength = 63u;
constexpr size_t kMaxDomainLength = 253u;
constexpr size_t kMaxDomainLengthWithDot = 254u;
constexpr size_t kMaxInputDomainLength = 4096u;

inline bool IsAsciiAlpha(unsigned char c) {
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

inline bool IsAsciiDigit(unsigned char c) { return c >= '0' && c <= '9'; }

inline int HexValue(unsigned char c) {
  if (c >= '0' && c <= '9') return static_cast<int>(c - '0');
  if (c >= 'a' && c <= 'f') return static_cast<int>(c - 'a') + 10;
  if (c >= 'A' && c <= 'F') return static_cast<int>(c - 'A') + 10;
  return -1;
}

// translation of IdnaWriteWrapper / Adapt из RFC 3492 §6.1:
// fn adapt(delta, numpoints, firsttime):
//   delta = firsttime ? delta / damp : delta >> 1
//   delta += delta / numpoints
//   k = 0
//   while delta > ((base - tmin) * tmax) / 2:
//     delta /= base - tmin
//     k += base
//   return k + (((base - tmin + 1) * delta) / (delta + skew))
uint32_t Adapt(uint64_t delta, uint64_t numPoints, bool firstTime) {
  delta = firstTime ? (delta / kDamp) : (delta >> 1);
  delta += delta / numPoints;
  uint64_t k = 0;
  while (delta > ((kBase - kTMin) * kTMax) / 2u) {
    delta /= (kBase - kTMin);
    k += kBase;
  }
  return static_cast<uint32_t>(
      k + ((kBase - kTMin + 1u) * delta) / (delta + kSkew));
}

inline char EncodeDigit(uint32_t d) {
  return (d < 26u) ? static_cast<char>('a' + d)
                   : static_cast<char>('0' + (d - 26u));
}

inline int DecodeDigit(char ch) {
  if (ch >= 'a' && ch <= 'z') return ch - 'a';
  if (ch >= 'A' && ch <= 'Z') return ch - 'A';
  if (ch >= '0' && ch <= '9') return 26 + (ch - '0');
  return -1;
}

inline bool IsUnicodeBmpNonChar(uint32_t cp) {
  return (cp >= 0xFDD0u && cp <= 0xFDEFu) || ((cp & 0xFFFFu) == 0xFFFEu) ||
         ((cp & 0xFFFFu) == 0xFFFFu);
}

inline bool IsDisallowedUnicodeCodePoint(uint32_t cp) {
  if (cp <= 0x20u) return true;
  if (cp >= 0x7Fu && cp <= 0x9Fu) return true;  // DEL и C1 controls
  if (cp >= 0xD800u && cp <= 0xDFFFu) return true;  // суррогаты
  if (cp > 0x10FFFFu) return true;
  if (cp == 0xFFFDu) return true;
  if (IsUnicodeBmpNonChar(cp)) return true;
  // Пробельные и разделительные символы Unicode.
  if (cp == 0x00A0u || cp == 0x1680u || (cp >= 0x2000u && cp <= 0x200Bu) ||
      cp == 0x2028u || cp == 0x2029u || cp == 0x202Fu || cp == 0x205Fu ||
      cp == 0x3000u || cp == 0xFEFFu) {
    return true;
  }
  return false;
}

// Полноразмерные ASCII-символы U+FF01..U+FF5E сводятся к ASCII-диапазону
// U+0021..U+007E, а идеографические точки U+3002 / U+FF0E / U+FF61 — к '.'.
inline uint32_t MapUts46CodePoint(uint32_t cp) {
  if (cp >= 0xFF01u && cp <= 0xFF5Eu) {
    cp -= 0xFEE0u;
  }
  if (cp == 0x3002u || cp == 0xFF0Eu || cp == 0xFF61u) {
    return '.';
  }
  if (cp == 0x00B5u) {
    return 0x03BCu;  // micro sign -> Greek small mu
  }
  // ASCII uppercase.
  if (cp >= 'A' && cp <= 'Z') {
    return cp + 0x20u;
  }
  // Latin-1 Supplement uppercase (À-Ö, Ø-Þ).
  if ((cp >= 0x00C0u && cp <= 0x00D6u) || (cp >= 0x00D8u && cp <= 0x00DEu)) {
    return cp + 0x20u;
  }
  // Latin Extended-A uppercase -> lowercase (точные пары, без сдвига нижнего регистра).
  if ((cp >= 0x0100u && cp <= 0x012Eu && (cp % 2u) == 0u) ||
      (cp >= 0x0132u && cp <= 0x0136u && (cp % 2u) == 0u) ||
      (cp >= 0x0139u && cp <= 0x0147u && (cp % 2u) == 1u) ||
      (cp >= 0x014Au && cp <= 0x0152u && (cp % 2u) == 0u) ||
      (cp >= 0x0154u && cp <= 0x0176u && (cp % 2u) == 0u) ||
      (cp >= 0x0179u && cp <= 0x017Du && (cp % 2u) == 1u)) {
    return cp + 1u;
  }
  if (cp == 0x0178u) {
    return 0x00FFu;  // Ÿ -> ÿ
  }
  // Greek uppercase (Α-Ω без пропуска U+03A2).
  if ((cp >= 0x0391u && cp <= 0x03A1u) || (cp >= 0x03A3u && cp <= 0x03ABu)) {
    return cp + 0x20u;
  }
  // Cyrillic uppercase (Ѐ-Џ, А-Я).
  if (cp >= 0x0400u && cp <= 0x040Fu) {
    return cp + 0x50u;
  }
  if (cp >= 0x0410u && cp <= 0x042Fu) {
    return cp + 0x20u;
  }
  return cp;
}

// Таблица NFC-композиции для основных диакритических сочетаний.
uint32_t TryComposeNfc(uint32_t base, uint32_t combining) {
  switch (combining) {
    case 0x0300u:  // combining grave accent
      if (base == 'a') return 0x00E0u;
      if (base == 'e') return 0x00E8u;
      if (base == 'i') return 0x00ECu;
      if (base == 'o') return 0x00F2u;
      if (base == 'u') return 0x00F9u;
      break;
    case 0x0301u:  // combining acute accent
      if (base == 'a') return 0x00E1u;
      if (base == 'c') return 0x0107u;
      if (base == 'e') return 0x00E9u;
      if (base == 'i') return 0x00EDu;
      if (base == 'l') return 0x013Au;
      if (base == 'n') return 0x0144u;
      if (base == 'o') return 0x00F3u;
      if (base == 'r') return 0x0155u;
      if (base == 's') return 0x015Bu;
      if (base == 'u') return 0x00FAu;
      if (base == 'y') return 0x00FDu;
      if (base == 'z') return 0x017Au;
      break;
    case 0x0302u:  // combining circumflex accent
      if (base == 'a') return 0x00E2u;
      if (base == 'c') return 0x0109u;
      if (base == 'e') return 0x00EAu;
      if (base == 'g') return 0x011Du;
      if (base == 'h') return 0x0125u;
      if (base == 'i') return 0x00EEu;
      if (base == 'j') return 0x0135u;
      if (base == 'o') return 0x00F4u;
      if (base == 's') return 0x015Du;
      if (base == 'u') return 0x00FBu;
      if (base == 'w') return 0x0175u;
      if (base == 'y') return 0x0177u;
      break;
    case 0x0303u:  // combining tilde
      if (base == 'a') return 0x00E3u;
      if (base == 'n') return 0x00F1u;
      if (base == 'o') return 0x00F5u;
      break;
    case 0x0304u:  // combining macron
      if (base == 'a') return 0x0101u;
      if (base == 'e') return 0x0113u;
      if (base == 'i') return 0x012Bu;
      if (base == 'o') return 0x014Du;
      if (base == 'u') return 0x016Bu;
      break;
    case 0x0306u:  // combining breve
      if (base == 'a') return 0x0103u;
      if (base == 'g') return 0x011Fu;
      if (base == 'u') return 0x016Du;
      if (base == 0x0438u) return 0x0439u;  // и + брева -> й
      break;
    case 0x0307u:  // combining dot above
      if (base == 'e') return 0x0117u;
      if (base == 'z') return 0x017Cu;
      break;
    case 0x0308u:  // combining diaeresis
      if (base == 'a') return 0x00E4u;
      if (base == 'e') return 0x00EBu;
      if (base == 'i') return 0x00EFu;
      if (base == 'o') return 0x00F6u;
      if (base == 'u') return 0x00FCu;
      if (base == 'y') return 0x00FFu;
      if (base == 0x0435u) return 0x0451u;  // е + диерезис -> ё
      break;
    case 0x030Au:  // combining ring above
      if (base == 'a') return 0x00E5u;
      if (base == 'u') return 0x016Fu;
      break;
    case 0x030Bu:  // combining double acute accent
      if (base == 'o') return 0x0151u;
      if (base == 'u') return 0x0171u;
      break;
    case 0x030Cu:  // combining caron
      if (base == 'c') return 0x010Du;
      if (base == 'd') return 0x010Fu;
      if (base == 'e') return 0x011Bu;
      if (base == 'n') return 0x0148u;
      if (base == 'r') return 0x0159u;
      if (base == 's') return 0x0161u;
      if (base == 't') return 0x0165u;
      if (base == 'z') return 0x017Eu;
      break;
    case 0x0327u:  // combining cedilla
      if (base == 'c') return 0x00E7u;
      if (base == 's') return 0x015Fu;
      if (base == 't') return 0x0163u;
      break;
    case 0x0328u:  // combining ogonek
      if (base == 'a') return 0x0105u;
      if (base == 'e') return 0x0119u;
      if (base == 'i') return 0x012Fu;
      if (base == 'u') return 0x0173u;
      break;
    default:
      break;
  }
  return 0u;
}

bool IsCombiningMark(uint32_t cp) {
  return (cp >= 0x0300u && cp <= 0x036Fu) || (cp >= 0x1AB0u && cp <= 0x1AFFu) ||
         (cp >= 0x1DC0u && cp <= 0x1DFFu) || (cp >= 0x20D0u && cp <= 0x20FFu) ||
         (cp >= 0xFE20u && cp <= 0xFE2Fu);
}

// Классификация символов для проверки Bidi по RFC 5893 (упрощённая, но точная
// для основных письменностей RTL: иврит, арабский, сирийский, тана, нко).
enum class BidiClass {
  L,     // буквы LTR (латиница, греческий, кириллица и т.п.)
  R,     // иврит, сирийский R
  AL,    // арабский, иврит AL, тана, нко
  AN,    // арабско-индийские цифры
  EN,    // европейские цифры 0-9
  ES,    // '+' '-'
  CS,    // ',' '.' ':' '/'
  ET,    // '#' '$' '%' и т.п.
  ON,    // прочие нейтральные
  NSM,   // комбинирующие метки
};

BidiClass ClassifyBidi(uint32_t cp) {
  if (IsCombiningMark(cp)) return BidiClass::NSM;
  if (cp >= '0' && cp <= '9') return BidiClass::EN;
  if (cp == '+' || cp == '-') return BidiClass::ES;
  if (cp == ',' || cp == '.' || cp == ':' || cp == '/') return BidiClass::CS;
  if (cp == '#' || cp == '$' || cp == '%' || cp == '&' || cp == '*' ||
      cp == '@') {
    return BidiClass::ET;
  }
  if (cp >= 0x0660u && cp <= 0x0669u) return BidiClass::AN;
  if (cp >= 0x06F0u && cp <= 0x06F9u) return BidiClass::EN;  // extended Arabic-Indic
  // Иврит (R).
  if ((cp >= 0x05D0u && cp <= 0x05EAu) || (cp >= 0x05EFu && cp <= 0x05F2u) ||
      (cp >= 0xFB1Du && cp <= 0xFB4Fu)) {
    return BidiClass::R;
  }
  // Арабский / сирийский / тана / нко (AL / R).
  if ((cp >= 0x0620u && cp <= 0x064Au) || (cp >= 0x066Eu && cp <= 0x06D5u) ||
      (cp >= 0x0710u && cp <= 0x072Fu) || (cp >= 0x0780u && cp <= 0x07A5u) ||
      (cp >= 0x07B1u && cp <= 0x07BFu) || (cp >= 0x07CAu && cp <= 0x07E7u) ||
      (cp >= 0x0840u && cp <= 0x0858u) || (cp >= 0x08A0u && cp <= 0x08B4u) ||
      (cp >= 0x08B6u && cp <= 0x08BDu) || (cp >= 0xFB50u && cp <= 0xFDFFu) ||
      (cp >= 0xFE70u && cp <= 0xFEFFu)) {
    return BidiClass::AL;
  }
  // ASCII и латиница / греческий / кириллица (L).
  if (IsAsciiAlpha(static_cast<unsigned char>(cp & 0xFFu)) && cp < 0x80u) {
    return BidiClass::L;
  }
  if (cp >= 0x00C0u && cp <= 0x02B8u) return BidiClass::L;
  if (cp >= 0x0370u && cp <= 0x058Fu) return BidiClass::L;
  if (cp >= 0x2C00u && cp <= 0x2C5Fu) return BidiClass::L;
  if (cp >= 0x3040u && cp <= 0x30FFu) return BidiClass::L;
  if (cp >= 0x4E00u && cp <= 0x9FFFu) return BidiClass::L;
  if (cp >= 0xAC00u && cp <= 0xD7AFu) return BidiClass::L;
  return BidiClass::ON;
}

// Проверка правил Bidi из RFC 5893 для метки.
bool ValidateBidiLabel(const std::vector<uint32_t>& cps) {
  if (cps.empty()) return true;
  bool hasRtl = false;
  bool hasLtr = false;
  bool hasEn = false;
  bool hasAn = false;
  for (uint32_t cp : cps) {
    switch (ClassifyBidi(cp)) {
      case BidiClass::R:
      case BidiClass::AL:
      case BidiClass::AN:
        hasRtl = true;
        break;
      case BidiClass::L:
        hasLtr = true;
        break;
      default:
        break;
    }
    if (cp >= '0' && cp <= '9') hasEn = true;
    if (cp >= 0x0660u && cp <= 0x0669u) hasAn = true;
  }

  if (!hasRtl) {
    return true;  // чистая LTR-метка
  }
  if (hasLtr) {
    return false;  // смешивать RTL и LTR в одной метке запрещено (RFC 5893)
  }
  if (hasEn && hasAn) {
    return false;
  }

  const BidiClass first = ClassifyBidi(cps.front());
  if (first != BidiClass::R && first != BidiClass::AL &&
      first != BidiClass::AN) {
    return false;
  }
  const BidiClass last = ClassifyBidi(cps.back());
  if (last != BidiClass::R && last != BidiClass::AL && last != BidiClass::EN &&
      last != BidiClass::AN) {
    return false;
  }
  for (uint32_t cp : cps) {
    const BidiClass cls = ClassifyBidi(cp);
    if (cls == BidiClass::L) {
      return false;
    }
  }
  return true;
}

inline bool HasPrefixCaseInsensitive(std::string_view str,
                                     std::string_view prefix) {
  if (str.size() < prefix.size()) return false;
  for (size_t i = 0; i < prefix.size(); ++i) {
    unsigned char a = static_cast<unsigned char>(str[i]);
    unsigned char b = static_cast<unsigned char>(prefix[i]);
    if (a >= 'A' && a <= 'Z') a += 0x20u;
    if (b >= 'A' && b <= 'Z') b += 0x20u;
    if (a != b) return false;
  }
  return true;
}

inline std::string ToAsciiLower(std::string_view s) {
  std::string out(s);
  for (char& ch : out) {
    if (ch >= 'A' && ch <= 'Z') {
      ch = static_cast<char>(ch + ('a' - 'A'));
    }
  }
  return out;
}

// Разбиение домена на метки с поддержкой завершающей точки.
std::vector<std::string_view> SplitDomainLabels(std::string_view input,
                                                bool& trailingDot,
                                                bool& valid) {
  valid = true;
  trailingDot = false;
  std::vector<std::string_view> labels;
  if (input.empty()) {
    valid = false;
    return labels;
  }

  size_t start = 0;
  bool endsWithDot = (input.back() == '.');
  size_t effectiveLen = endsWithDot ? input.size() - 1u : input.size();
  if (effectiveLen == 0) {
    // Домен "." не допускается.
    valid = false;
    return labels;
  }
  trailingDot = endsWithDot;

  for (size_t i = 0; i <= effectiveLen; ++i) {
    if (i == effectiveLen || input[i] == '.') {
      std::string_view label = input.substr(start, i - start);
      if (label.empty()) {
        valid = false;
        return labels;
      }
      labels.push_back(label);
      start = i + 1;
    }
  }
  return labels;
}

// Проверка уже готовой ASCII-метки.
bool ValidateAsciiLabel(std::string_view label, bool allowAnyGlyphfulAscii) {
  if (label.empty() || label.size() > kMaxLabelLength) return false;
  if (label.front() == '-' || label.back() == '-') return false;
  if (label.size() >= 4 && label[2] == '-' && label[3] == '-') {
    if (!HasPrefixCaseInsensitive(label, "xn--")) {
      return false;
    }
  }
  for (unsigned char ch : label) {
    if (ch >= 0x80u) return false;
    if (IsForbiddenDomainCodePoint(ch)) return false;
    if (!allowAnyGlyphfulAscii) {
      // AsciiDenyList::URL также запрещает glyphless-управляющие (уже покрыты
      // is_forbidden_domain_code_point для <= 0x20 и 0x7F).
    }
  }
  return true;
}

// Проверка валидности Unicode-метки перед Punycode-кодированием.
bool ValidateUnicodeLabel(const std::vector<uint32_t>& cps,
                          bool allowAnyGlyphfulAscii) {
  if (cps.empty()) return false;
  for (size_t i = 0; i < cps.size(); ++i) {
    const uint32_t cp = cps[i];
    if (IsDisallowedUnicodeCodePoint(cp)) return false;
    if (cp < 0x80u && IsForbiddenDomainCodePoint(static_cast<unsigned char>(cp))) {
      return false;
    }
    if (i == 0 && cp == '-') return false;
    if (i == cps.size() - 1u && cp == '-') return false;
  }
  if (cps.size() >= 4 && cps[2] == '-' && cps[3] == '-') {
    return false;
  }
  if (!ValidateBidiLabel(cps)) {
    return false;
  }
  (void)allowAnyGlyphfulAscii;
  return true;
}

// Внутренняя конвертация Unicode-домена в ASCII-метки.
bool ConvertDomainToAscii(std::string_view input, std::string& output,
                          bool allowAnyGlyphfulAscii) {
  output.clear();
  if (input.empty() || input.size() > kMaxInputDomainLength) {
    return false;
  }

  // Percent-декодирование используется только в DomainToDisplayAndAscii;
  // обычный DomainToAscii получает уже декодированную строку.

  // Проверка чисто ASCII быстрого пути: разделяем и нормализуем каждую метку.
  std::vector<uint32_t> rawCps;
  if (!Utf8ToCodepoints(input, rawCps)) {
    return false;
  }

  // UTS #46 mapping + lowercase.
  std::vector<uint32_t> mapped;
  mapped.reserve(rawCps.size());
  for (uint32_t cp : rawCps) {
    mapped.push_back(MapUts46CodePoint(cp));
  }

  // NFC-композиция базовых букв с комбинирующими метками.
  std::vector<uint32_t> normalized;
  normalized.reserve(mapped.size());
  for (uint32_t cp : mapped) {
    if (!normalized.empty() && IsCombiningMark(cp)) {
      const uint32_t composed = TryComposeNfc(normalized.back(), cp);
      if (composed != 0u) {
        normalized.back() = composed;
        continue;
      }
    }
    normalized.push_back(cp);
  }

  // Разбиение по точкам '.'.
  std::vector<std::vector<uint32_t>> labelCpsList;
  bool trailingDot = false;
  size_t startIdx = 0;
  size_t effectiveLen = normalized.size();
  if (!normalized.empty() && normalized.back() == '.') {
    trailingDot = true;
    --effectiveLen;
  }
  if (effectiveLen == 0) {
    return false;
  }
  for (size_t i = 0; i <= effectiveLen; ++i) {
    if (i == effectiveLen || normalized[i] == '.') {
      if (i == startIdx) return false;  // пустая метка
      labelCpsList.emplace_back(normalized.begin() + static_cast<ptrdiff_t>(startIdx),
                                normalized.begin() + static_cast<ptrdiff_t>(i));
      startIdx = i + 1;
    }
  }

  std::string asciiResult;
  for (size_t li = 0; li < labelCpsList.size(); ++li) {
    const auto& labelCps = labelCpsList[li];
    if (li > 0) asciiResult.push_back('.');

    // Проверяем наличие не-ASCII code points.
    bool hasNonAscii = false;
    for (uint32_t cp : labelCps) {
      if (cp >= 0x80u) {
        hasNonAscii = true;
        break;
      }
    }

    if (!hasNonAscii) {
      std::string asciiLabel;
      asciiLabel.reserve(labelCps.size());
      for (uint32_t cp : labelCps) {
        asciiLabel.push_back(static_cast<char>(cp));
      }

      if (HasPrefixCaseInsensitive(asciiLabel, "xn--")) {
        // Проверяем валидность существующей ACE-метки через декодирование.
        std::string decodedUtf8;
        if (!PunycodeDecode(std::string_view(asciiLabel).substr(4),
                            decodedUtf8)) {
          return false;
        }
        const std::string canonicalLabel = ToAsciiLower(asciiLabel);
        if (!ValidateAsciiLabel(canonicalLabel, allowAnyGlyphfulAscii)) {
          return false;
        }
        // Проверяем, что декодированные code points допустимы.
        std::vector<uint32_t> decodedCps;
        if (!Utf8ToCodepoints(decodedUtf8, decodedCps)) {
          return false;
        }
        if (!ValidateUnicodeLabel(decodedCps, allowAnyGlyphfulAscii)) {
          return false;
        }
        asciiResult.append(canonicalLabel);
      } else {
        if (!ValidateAsciiLabel(asciiLabel, allowAnyGlyphfulAscii)) {
          return false;
        }
        asciiResult.append(asciiLabel);
      }
    } else {
      if (!ValidateUnicodeLabel(labelCps, allowAnyGlyphfulAscii)) {
        return false;
      }
      std::string utf8Label;
      CodepointsToUtf8(labelCps, utf8Label);
      std::string puny;
      if (!PunycodeEncode(utf8Label, puny)) {
        return false;
      }
      std::string aceLabel = "xn--" + puny;
      if (aceLabel.size() > kMaxLabelLength) {
        return false;
      }
      asciiResult.append(aceLabel);
    }
  }

  if (trailingDot) {
    asciiResult.push_back('.');
  }

  if (asciiResult.size() > kMaxDomainLengthWithDot) {
    return false;
  }
  if (!trailingDot && asciiResult.size() > kMaxDomainLength) {
    return false;
  }

  output = std::move(asciiResult);
  return true;
}

// Внутренняя конвертация ASCII/ACE-домена в Unicode (для DomainToUnicode).
bool ConvertDomainToUnicode(std::string_view input, std::string& output,
                            bool allowAnyGlyphfulAscii) {
  output.clear();
  if (input.empty() || input.size() > kMaxInputDomainLength) {
    return false;
  }
  // Вход для DomainToUnicode должен быть ASCII (или валидным UTS46 ASCII).
  for (unsigned char ch : input) {
    if (ch >= 0x80u || IsForbiddenDomainCodePoint(ch)) {
      return false;
    }
  }

  bool trailingDot = false;
  bool valid = true;
  const auto labels = SplitDomainLabels(input, trailingDot, valid);
  if (!valid) return false;

  std::string result;
  for (size_t i = 0; i < labels.size(); ++i) {
    if (i > 0) result.push_back('.');
    const std::string lowerLabel = ToAsciiLower(labels[i]);
    if (!ValidateAsciiLabel(lowerLabel, allowAnyGlyphfulAscii)) {
      return false;
    }
    if (HasPrefixCaseInsensitive(lowerLabel, "xn--")) {
      std::string decoded;
      if (!PunycodeDecode(std::string_view(lowerLabel).substr(4), decoded)) {
        return false;
      }
      std::vector<uint32_t> cps;
      if (!Utf8ToCodepoints(decoded, cps)) return false;
      if (!ValidateUnicodeLabel(cps, allowAnyGlyphfulAscii)) return false;
      result.append(decoded);
    } else {
      result.append(lowerLabel);
    }
  }
  if (trailingDot) result.push_back('.');
  output = std::move(result);
  return true;
}

}  // namespace

bool IsForbiddenDomainCodePoint(unsigned char b) {
  // Точное соответствие is_forbidden_domain_code_point из idna_glue/src/lib.rs.
  if (b <= 0x20u || b == 0x7Fu) return true;
  switch (b) {
    case '%':
    case '#':
    case '/':
    case ':':
    case '<':
    case '>':
    case '?':
    case '@':
    case '[':
    case '\\':
    case ']':
    case '^':
    case '|':
      return true;
    default:
      return false;
  }
}

bool Utf8ToCodepoints(std::string_view input, std::vector<uint32_t>& out) {
  out.clear();
  out.reserve(input.size());
  const auto* bytes = reinterpret_cast<const unsigned char*>(input.data());
  const size_t len = input.size();
  size_t i = 0;

  while (i < len) {
    const unsigned char b0 = bytes[i];
    if (b0 < 0x80u) {
      out.push_back(b0);
      ++i;
    } else if ((b0 & 0xE0u) == 0xC0u) {
      if (i + 1 >= len) return false;
      const unsigned char b1 = bytes[i + 1];
      if ((b1 & 0xC0u) != 0x80u) return false;
      const uint32_t cp =
          (static_cast<uint32_t>(b0 & 0x1Fu) << 6) |
          static_cast<uint32_t>(b1 & 0x3Fu);
      if (cp < 0x80u) return false;  // overlong
      out.push_back(cp);
      i += 2;
    } else if ((b0 & 0xF0u) == 0xE0u) {
      if (i + 2 >= len) return false;
      const unsigned char b1 = bytes[i + 1];
      const unsigned char b2 = bytes[i + 2];
      if ((b1 & 0xC0u) != 0x80u || (b2 & 0xC0u) != 0x80u) return false;
      const uint32_t cp =
          (static_cast<uint32_t>(b0 & 0x0Fu) << 12) |
          (static_cast<uint32_t>(b1 & 0x3Fu) << 6) |
          static_cast<uint32_t>(b2 & 0x3Fu);
      if (cp < 0x800u) return false;             // overlong
      if (cp >= 0xD800u && cp <= 0xDFFFu) return false;  // суррогат
      out.push_back(cp);
      i += 3;
    } else if ((b0 & 0xF8u) == 0xF0u) {
      if (i + 3 >= len) return false;
      const unsigned char b1 = bytes[i + 1];
      const unsigned char b2 = bytes[i + 2];
      const unsigned char b3 = bytes[i + 3];
      if ((b1 & 0xC0u) != 0x80u || (b2 & 0xC0u) != 0x80u ||
          (b3 & 0xC0u) != 0x80u) {
        return false;
      }
      const uint32_t cp =
          (static_cast<uint32_t>(b0 & 0x07u) << 18) |
          (static_cast<uint32_t>(b1 & 0x3Fu) << 12) |
          (static_cast<uint32_t>(b2 & 0x3Fu) << 6) |
          static_cast<uint32_t>(b3 & 0x3Fu);
      if (cp < 0x10000u || cp > 0x10FFFFu) return false;
      out.push_back(cp);
      i += 4;
    } else {
      return false;
    }
  }
  return true;
}

void CodepointsToUtf8(const std::vector<uint32_t>& cps, std::string& out) {
  out.clear();
  out.reserve(cps.size());
  for (uint32_t cp : cps) {
    if (cp < 0x80u) {
      out.push_back(static_cast<char>(cp));
    } else if (cp < 0x800u) {
      out.push_back(static_cast<char>(0xC0u | (cp >> 6)));
      out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else if (cp < 0x10000u) {
      out.push_back(static_cast<char>(0xE0u | (cp >> 12)));
      out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
      out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else if (cp <= 0x10FFFFu) {
      out.push_back(static_cast<char>(0xF0u | (cp >> 18)));
      out.push_back(static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu)));
      out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
      out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    }
  }
}

bool PunycodeEncode(std::string_view input, std::string& output) {
  output.clear();
  std::vector<uint32_t> cps;
  if (!Utf8ToCodepoints(input, cps)) {
    return false;
  }
  if (cps.empty()) {
    return true;
  }

  // Копируем базовые ASCII-символы (cp < 0x80) и считаем их количество.
  size_t b = 0;
  for (uint32_t cp : cps) {
    if (cp < 0x80u) {
      output.push_back(static_cast<char>(cp));
      ++b;
    }
  }
  size_t h = b;
  if (b > 0) {
    output.push_back(kDelimiter);
  }

  uint32_t n = kInitialN;
  uint64_t delta = 0;
  uint32_t bias = kInitialBias;

  while (h < cps.size()) {
    // Находим минимальный code point >= n.
    uint32_t m = std::numeric_limits<uint32_t>::max();
    for (uint32_t cp : cps) {
      if (cp >= n && cp < m) {
        m = cp;
      }
    }
    if (m == std::numeric_limits<uint32_t>::max()) {
      return false;
    }

    // Защита от переполнения: delta += (m - n) * (h + 1).
    const uint64_t step = static_cast<uint64_t>(m - n);
    const uint64_t numPoints = static_cast<uint64_t>(h) + 1ULL;
    if (step > 0 && numPoints > (kMaxInt - delta) / step) {
      return false;
    }
    delta += step * numPoints;
    n = m;

    for (uint32_t cp : cps) {
      if (cp < n) {
        if (delta == kMaxInt) {
          return false;
        }
        ++delta;
      } else if (cp == n) {
        uint64_t q = delta;
        uint32_t k = kBase;
        for (;;) {
          const uint32_t t =
              (k <= bias)
                  ? kTMin
                  : ((k >= bias + kTMax) ? kTMax : (k - bias));
          if (q < t) {
            break;
          }
          const uint32_t digit =
              t + static_cast<uint32_t>((q - t) % (kBase - t));
          output.push_back(EncodeDigit(digit));
          q = (q - t) / (kBase - t);
          if (k > kMaxInt - kBase) {
            return false;
          }
          k += kBase;
        }
        output.push_back(EncodeDigit(static_cast<uint32_t>(q)));
        bias = Adapt(delta, numPoints, h == b);
        delta = 0;
        ++h;
      }
    }
    if (delta == kMaxInt) {
      return false;
    }
    ++delta;
    if (n == 0xFFFFFFFFu) {
      return false;
    }
    ++n;
  }

  return true;
}

bool PunycodeDecode(std::string_view input, std::string& output) {
  output.clear();
  if (input.empty()) {
    return true;
  }

  std::vector<uint32_t> cps;
  size_t index = 0;

  // Ищем последний разделитель '-': всё до него — базовые ASCII-символы.
  size_t lastDelim = input.rfind(kDelimiter);
  if (lastDelim != std::string_view::npos) {
    for (size_t i = 0; i < lastDelim; ++i) {
      const auto ch = static_cast<unsigned char>(input[i]);
      if (ch >= 0x80u) {
        return false;
      }
      cps.push_back(static_cast<uint32_t>(ch));
    }
    index = lastDelim + 1;
  }

  uint32_t n = kInitialN;
  uint64_t i = 0;
  uint32_t bias = kInitialBias;

  while (index < input.size()) {
    const uint64_t oldi = i;
    uint64_t w = 1;
    uint32_t k = kBase;

    for (;;) {
      if (index >= input.size()) {
        return false;
      }
      const int digit = DecodeDigit(input[index++]);
      if (digit < 0) {
        return false;
      }
      if (static_cast<uint64_t>(digit) > (kMaxInt - i) / w) {
        return false;
      }
      i += static_cast<uint64_t>(digit) * w;

      const uint32_t t =
          (k <= bias) ? kTMin
                      : ((k >= bias + kTMax) ? kTMax : (k - bias));
      if (static_cast<uint32_t>(digit) < t) {
        break;
      }
      if (w > kMaxInt / (kBase - t)) {
        return false;
      }
      w *= (kBase - t);
      if (k > kMaxInt - kBase) {
        return false;
      }
      k += kBase;
    }

    const uint64_t outLen = static_cast<uint64_t>(cps.size()) + 1ULL;
    bias = Adapt(i - oldi, outLen, oldi == 0);
    if (i / outLen > static_cast<uint64_t>(kMaxInt - n)) {
      return false;
    }
    n += static_cast<uint32_t>(i / outLen);
    i %= outLen;

    // Проверяем допустимость code point (не суррогат, в пределах Unicode).
    if (n > 0x10FFFFu || (n >= 0xD800u && n <= 0xDFFFu)) {
      return false;
    }

    cps.insert(cps.begin() + static_cast<ptrdiff_t>(i), n);
    ++i;
  }

  CodepointsToUtf8(cps, output);
  return true;
}

bool DomainToAscii(std::string_view input, std::string& output,
                   bool allow_any_glyphful_ascii) {
  return ConvertDomainToAscii(input, output, allow_any_glyphful_ascii);
}

bool DomainToUnicode(std::string_view input, std::string& output,
                     bool allow_any_glyphful_ascii) {
  return ConvertDomainToUnicode(input, output, allow_any_glyphful_ascii);
}

bool DomainToDisplay(std::string_view input, std::string& output,
                     bool allow_any_glyphful_ascii) {
  return ConvertDomainToUnicode(input, output, allow_any_glyphful_ascii);
}

void PercentDecode(std::string_view input, std::string& output) {
  output.clear();
  output.reserve(input.size());
  const size_t len = input.size();
  for (size_t i = 0; i < len; ++i) {
    if (input[i] == '%' && i + 2 < len) {
      const int hi = HexValue(static_cast<unsigned char>(input[i + 1]));
      const int lo = HexValue(static_cast<unsigned char>(input[i + 2]));
      if (hi >= 0 && lo >= 0) {
        output.push_back(static_cast<char>((hi << 4) | lo));
        i += 2;
        continue;
      }
    }
    output.push_back(input[i]);
  }
}

bool DomainToDisplayAndAscii(std::string_view input,
                             std::string& display_out,
                             std::string& ascii_out) {
  display_out.clear();
  ascii_out.clear();

  std::string unpercent;
  PercentDecode(input, unpercent);

  if (!DomainToAscii(unpercent, ascii_out, false)) {
    return false;
  }
  if (!DomainToUnicode(ascii_out, display_out, false)) {
    return false;
  }
  return true;
}

void RecoverKeywordFromPunycode(std::string_view input, std::string& output) {
  output.clear();
  bool seenLabel = false;
  size_t start = 0;
  const size_t len = input.size();
  for (size_t i = 0; i <= len; ++i) {
    if (i == len || input[i] == '.') {
      if (seenLabel) {
        output.push_back('.');
      }
      seenLabel = true;
      const std::string_view label = input.substr(start, i - start);
      if (HasPrefixCaseInsensitive(label, "xn--")) {
        std::string decoded;
        if (PunycodeDecode(label.substr(4), decoded)) {
          output.append(decoded);
        } else {
          output.append(label);
        }
      } else {
        output.append(label);
      }
      start = i + 1;
    }
  }
}

}  // namespace network::url
