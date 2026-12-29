/* MPL 2.0 - platform/encoding/encoding_rs
 *
 * Реализация всех 39 кодировок WHATWG поверх побитово-точных таблиц
 * `platform/encoding/data_tables.hpp` (перевод `third_party/rust/encoding_rs/src/`).
 */
#include "platform/encoding/encoding_rs.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <unordered_map>

#include "platform/encoding/data_tables.hpp"

namespace platform::encoding {

namespace {

using namespace data;

void AppendUtf8(uint32_t cp, std::string& out) {
  if (cp < 0x80U) {
    out.push_back(static_cast<char>(cp));
  } else if (cp < 0x800U) {
    out.push_back(static_cast<char>(0xC0U | (cp >> 6)));
    out.push_back(static_cast<char>(0x80U | (cp & 0x3FU)));
  } else if (cp < 0x10000U) {
    out.push_back(static_cast<char>(0xE0U | (cp >> 12)));
    out.push_back(static_cast<char>(0x80U | ((cp >> 6) & 0x3FU)));
    out.push_back(static_cast<char>(0x80U | (cp & 0x3FU)));
  } else if (cp <= 0x10FFFFU) {
    out.push_back(static_cast<char>(0xF0U | (cp >> 18)));
    out.push_back(static_cast<char>(0x80U | ((cp >> 12) & 0x3FU)));
    out.push_back(static_cast<char>(0x80U | ((cp >> 6) & 0x3FU)));
    out.push_back(static_cast<char>(0x80U | (cp & 0x3FU)));
  } else {
    out.append("\xEF\xBF\xBD");
  }
}

void AppendReplacement(std::string& out) { out.append("\xEF\xBF\xBD"); }

void AppendHtmlNumericRef(uint32_t cp, std::string& out) {
  char buf[32];
  std::snprintf(buf, sizeof(buf), "&#%u;", cp);
  out.append(buf);
}

// Итератор кодовых точек UTF-8 для энкодера.
bool NextUtf8CodePoint(std::string_view s, size_t& pos, uint32_t& outCp) {
  if (pos >= s.size()) return false;
  uint8_t b0 = static_cast<uint8_t>(s[pos]);
  if (b0 < 0x80) {
    outCp = b0;
    ++pos;
    return true;
  }
  if (b0 >= 0xC2 && b0 <= 0xDF && pos + 1 < s.size()) {
    uint8_t b1 = static_cast<uint8_t>(s[pos + 1]);
    if ((b1 & 0xC0) == 0x80) {
      outCp = ((b0 & 0x1FU) << 6) | (b1 & 0x3FU);
      pos += 2;
      return true;
    }
  } else if (b0 >= 0xE0 && b0 <= 0xEF && pos + 2 < s.size()) {
    uint8_t b1 = static_cast<uint8_t>(s[pos + 1]);
    uint8_t b2 = static_cast<uint8_t>(s[pos + 2]);
    if ((b1 & 0xC0) == 0x80 && (b2 & 0xC0) == 0x80) {
      uint32_t cp = ((b0 & 0x0FU) << 12) | ((b1 & 0x3FU) << 6) | (b2 & 0x3FU);
      if (cp >= 0x800 && !(cp >= 0xD800 && cp <= 0xDFFF)) {
        outCp = cp;
        pos += 3;
        return true;
      }
    }
  } else if (b0 >= 0xF0 && b0 <= 0xF4 && pos + 3 < s.size()) {
    uint8_t b1 = static_cast<uint8_t>(s[pos + 1]);
    uint8_t b2 = static_cast<uint8_t>(s[pos + 2]);
    uint8_t b3 = static_cast<uint8_t>(s[pos + 3]);
    if ((b1 & 0xC0) == 0x80 && (b2 & 0xC0) == 0x80 && (b3 & 0xC0) == 0x80) {
      uint32_t cp = ((b0 & 0x07U) << 18) | ((b1 & 0x3FU) << 12) |
                    ((b2 & 0x3FU) << 6) | (b3 & 0x3FU);
      if (cp >= 0x10000 && cp <= 0x10FFFF) {
        outCp = cp;
        pos += 4;
        return true;
      }
    }
  }
  outCp = 0xFFFD;
  ++pos;
  return true;
}

//-----------------------------------------------------------------------------
// Вспомогательные функции lookup из upstream encoding_rs/src/data.rs
//-----------------------------------------------------------------------------

uint16_t MapWithRanges(const uint16_t* haystack, const uint16_t* other,
                       size_t len, uint16_t needle) {
  auto it = std::lower_bound(haystack, haystack + len, needle);
  size_t idx = static_cast<size_t>(it - haystack);
  if (idx < len && haystack[idx] == needle) return other[idx];
  if (idx == 0) return 0;
  return static_cast<uint16_t>(other[idx - 1] + (needle - haystack[idx - 1]));
}

std::optional<uint16_t> Jis0208SymbolDecode(size_t pointer) {
  for (size_t i = 0; i < kJIS0208_SYMBOL_TRIPLES.size(); i += 3) {
    size_t start = kJIS0208_SYMBOL_TRIPLES[i];
    size_t length = kJIS0208_SYMBOL_TRIPLES[i + 1];
    size_t diff = pointer - start;
    if (pointer >= start && diff < length) {
      return kJIS0208_SYMBOLS[diff + kJIS0208_SYMBOL_TRIPLES[i + 2]];
    }
  }
  return std::nullopt;
}

std::optional<uint16_t> Jis0208RangeDecode(size_t pointer) {
  for (size_t i = 0; i < kJIS0208_RANGE_TRIPLES.size(); i += 3) {
    size_t start = kJIS0208_RANGE_TRIPLES[i];
    size_t length = kJIS0208_RANGE_TRIPLES[i + 1];
    size_t diff = pointer - start;
    if (pointer >= start && diff < length) {
      return static_cast<uint16_t>(diff + kJIS0208_RANGE_TRIPLES[i + 2]);
    }
  }
  return std::nullopt;
}

std::optional<uint16_t> Jis0212AccentedDecode(size_t pointer) {
  for (size_t i = 0; i < kJIS0212_ACCENTED_TRIPLES.size(); i += 3) {
    size_t start = kJIS0212_ACCENTED_TRIPLES[i];
    size_t length = kJIS0212_ACCENTED_TRIPLES[i + 1];
    size_t diff = pointer - start;
    if (pointer >= start && diff < length) {
      uint16_t cand = kJIS0212_ACCENTED[diff + kJIS0212_ACCENTED_TRIPLES[i + 2]];
      return cand == 0 ? std::nullopt : std::optional<uint16_t>(cand);
    }
  }
  return std::nullopt;
}

bool Big5IsAstral(size_t rebasedPointer) {
  size_t word = rebasedPointer >> 5;
  if (word >= kBIG5_ASTRALNESS.size()) return false;
  return (kBIG5_ASTRALNESS[word] & (1U << (rebasedPointer & 0x1FU))) != 0;
}

uint16_t Big5LowBits(size_t rebasedPointer) {
  return rebasedPointer < kBIG5_LOW_BITS.size() ? kBIG5_LOW_BITS[rebasedPointer] : 0;
}

//-----------------------------------------------------------------------------
// Декодеры UTF-8, UTF-16, SingleByte, Big5, Shift_JIS, EUC-JP, ISO-2022-JP, EUC-KR, GB18030
//-----------------------------------------------------------------------------

DecodeResult DecodeUtf8(std::string_view input) {
  DecodeResult res;
  res.utf8.reserve(input.size());
  size_t i = 0;
  const size_t n = input.size();
  while (i < n) {
    uint8_t b0 = static_cast<uint8_t>(input[i]);
    if (b0 < 0x80) {
      res.utf8.push_back(static_cast<char>(b0));
      ++i;
      continue;
    }
    if (b0 >= 0xC2 && b0 <= 0xDF) {
      if (i + 1 < n && (static_cast<uint8_t>(input[i + 1]) & 0xC0) == 0x80) {
        res.utf8.append(input.substr(i, 2));
        i += 2;
        continue;
      }
      res.hadErrors = true;
      AppendReplacement(res.utf8);
      ++i;
      continue;
    }
    if (b0 >= 0xE0 && b0 <= 0xEF) {
      uint8_t lo = (b0 == 0xE0) ? 0xA0 : 0x80;
      uint8_t hi = (b0 == 0xED) ? 0x9F : 0xBF;
      if (i + 1 < n) {
        uint8_t b1 = static_cast<uint8_t>(input[i + 1]);
        if (b1 >= lo && b1 <= hi) {
          if (i + 2 < n && (static_cast<uint8_t>(input[i + 2]) & 0xC0) == 0x80) {
            res.utf8.append(input.substr(i, 3));
            i += 3;
            continue;
          }
          res.hadErrors = true;
          AppendReplacement(res.utf8);
          i += 2;
          continue;
        }
      }
      res.hadErrors = true;
      AppendReplacement(res.utf8);
      ++i;
      continue;
    }
    if (b0 >= 0xF0 && b0 <= 0xF4) {
      uint8_t lo = (b0 == 0xF0) ? 0x90 : 0x80;
      uint8_t hi = (b0 == 0xF4) ? 0x8F : 0xBF;
      if (i + 1 < n) {
        uint8_t b1 = static_cast<uint8_t>(input[i + 1]);
        if (b1 >= lo && b1 <= hi) {
          if (i + 2 < n && (static_cast<uint8_t>(input[i + 2]) & 0xC0) == 0x80) {
            if (i + 3 < n && (static_cast<uint8_t>(input[i + 3]) & 0xC0) == 0x80) {
              res.utf8.append(input.substr(i, 4));
              i += 4;
              continue;
            }
            res.hadErrors = true;
            AppendReplacement(res.utf8);
            i += 3;
            continue;
          }
          res.hadErrors = true;
          AppendReplacement(res.utf8);
          i += 2;
          continue;
        }
      }
      res.hadErrors = true;
      AppendReplacement(res.utf8);
      ++i;
      continue;
    }
    res.hadErrors = true;
    AppendReplacement(res.utf8);
    ++i;
  }
  return res;
}

DecodeResult DecodeUtf16(std::string_view input, bool bigEndian) {
  DecodeResult res;
  res.utf8.reserve(input.size());
  size_t i = 0;
  const size_t n = input.size();
  while (i + 1 < n) {
    uint8_t b0 = static_cast<uint8_t>(input[i]);
    uint8_t b1 = static_cast<uint8_t>(input[i + 1]);
    i += 2;
    uint16_t u = bigEndian ? static_cast<uint16_t>((b0 << 8) | b1)
                           : static_cast<uint16_t>(b0 | (b1 << 8));
    if (u >= 0xD800 && u <= 0xDBFF) {
      if (i + 1 < n) {
        uint8_t c0 = static_cast<uint8_t>(input[i]);
        uint8_t c1 = static_cast<uint8_t>(input[i + 1]);
        uint16_t low = bigEndian ? static_cast<uint16_t>((c0 << 8) | c1)
                                 : static_cast<uint16_t>(c0 | (c1 << 8));
        if (low >= 0xDC00 && low <= 0xDFFF) {
          i += 2;
          uint32_t cp = 0x10000U + (((u - 0xD800U) << 10) | (low - 0xDC00U));
          AppendUtf8(cp, res.utf8);
          continue;
        }
      }
      res.hadErrors = true;
      AppendReplacement(res.utf8);
    } else if (u >= 0xDC00 && u <= 0xDFFF) {
      res.hadErrors = true;
      AppendReplacement(res.utf8);
    } else {
      AppendUtf8(u, res.utf8);
    }
  }
  if (i < n) {
    res.hadErrors = true;
    AppendReplacement(res.utf8);
  }
  return res;
}

DecodeResult DecodeSingleByte(std::string_view input,
                              const std::array<uint16_t, 128>& table) {
  DecodeResult res;
  res.utf8.reserve(input.size() * 2);
  for (unsigned char ch : input) {
    if (ch < 0x80) {
      res.utf8.push_back(static_cast<char>(ch));
    } else {
      uint16_t cp = table[ch - 0x80];
      if (cp == 0) {
        res.hadErrors = true;
        AppendReplacement(res.utf8);
      } else {
        AppendUtf8(cp, res.utf8);
      }
    }
  }
  return res;
}

DecodeResult DecodeBig5(std::string_view input) {
  DecodeResult res;
  size_t i = 0;
  const size_t n = input.size();
  while (i < n) {
    uint8_t b = static_cast<uint8_t>(input[i++]);
    if (b < 0x80) {
      res.utf8.push_back(static_cast<char>(b));
      continue;
    }
    if (b < 0x81 || b > 0xFE || i >= n) {
      res.hadErrors = true;
      AppendReplacement(res.utf8);
      continue;
    }
    uint8_t leadOff = static_cast<uint8_t>(b - 0x81);
    uint8_t trail = static_cast<uint8_t>(input[i]);
    uint8_t trailOff = 0;
    if (trail >= 0x40 && trail <= 0x7E) {
      trailOff = static_cast<uint8_t>(trail - 0x40);
      ++i;
    } else if (trail >= 0xA1 && trail <= 0xFE) {
      trailOff = static_cast<uint8_t>(trail - 0x62);
      ++i;
    } else {
      res.hadErrors = true;
      AppendReplacement(res.utf8);
      if (trail >= 0x80) ++i;
      continue;
    }
    size_t pointer = static_cast<size_t>(leadOff) * 157U + trailOff;
    size_t rebased = pointer - 942U;
    uint16_t low = (pointer >= 942U) ? Big5LowBits(rebased) : 0;
    if (low == 0) {
      if (pointer == 1133) { AppendUtf8(0x00CA, res.utf8); AppendUtf8(0x0304, res.utf8); }
      else if (pointer == 1135) { AppendUtf8(0x00CA, res.utf8); AppendUtf8(0x030C, res.utf8); }
      else if (pointer == 1164) { AppendUtf8(0x00EA, res.utf8); AppendUtf8(0x0304, res.utf8); }
      else if (pointer == 1166) { AppendUtf8(0x00EA, res.utf8); AppendUtf8(0x030C, res.utf8); }
      else {
        res.hadErrors = true;
        AppendReplacement(res.utf8);
        if (trail < 0x80) --i;
      }
    } else if (Big5IsAstral(rebased)) {
      AppendUtf8(static_cast<uint32_t>(low) | 0x20000U, res.utf8);
    } else {
      AppendUtf8(low, res.utf8);
    }
  }
  return res;
}

DecodeResult DecodeShiftJis(std::string_view input) {
  DecodeResult res;
  size_t i = 0;
  const size_t n = input.size();
  while (i < n) {
    uint8_t b = static_cast<uint8_t>(input[i++]);
    if (b < 0x80) {
      res.utf8.push_back(static_cast<char>(b));
      continue;
    }
    if (b == 0x80) {
      AppendUtf8(0x80, res.utf8);
      continue;
    }
    if (b >= 0xA1 && b <= 0xDF) {
      AppendUtf8(0xFF61U + (b - 0xA1U), res.utf8);
      continue;
    }
    uint8_t leadOff = 0;
    if (b >= 0x81 && b <= 0x9F) leadOff = static_cast<uint8_t>(b - 0x81);
    else if (b >= 0xE0 && b <= 0xFC) leadOff = static_cast<uint8_t>(b - 0xC1);
    else {
      res.hadErrors = true;
      AppendReplacement(res.utf8);
      continue;
    }
    if (i >= n) {
      res.hadErrors = true;
      AppendReplacement(res.utf8);
      break;
    }
    uint8_t trail = static_cast<uint8_t>(input[i]);
    if (leadOff == 0x01 && trail >= 0x9F && trail < 0x9F + 0x53) {
      ++i;
      AppendUtf8(0x3041U + (trail - 0x9FU), res.utf8);
      continue;
    }
    uint8_t trailOff = 0;
    if (trail >= 0x40 && trail <= 0x7E) { trailOff = static_cast<uint8_t>(trail - 0x40); ++i; }
    else if (trail >= 0x80 && trail <= 0xFC) { trailOff = static_cast<uint8_t>(trail - 0x41); ++i; }
    else {
      res.hadErrors = true;
      AppendReplacement(res.utf8);
      if (trail >= 0x80) ++i;
      continue;
    }
    if (leadOff == 0x02 && trailOff < 0x56) {
      AppendUtf8(0x30A1U + trailOff, res.utf8);
      continue;
    }
    size_t ptr = static_cast<size_t>(leadOff) * 188U + trailOff;
    if (ptr >= 1410 && ptr - 1410 < kJIS0208_LEVEL1_KANJI.size()) {
      AppendUtf8(kJIS0208_LEVEL1_KANJI[ptr - 1410], res.utf8);
    } else if (ptr >= 4418 && ptr - 4418 < kJIS0208_LEVEL2_AND_ADDITIONAL_KANJI.size()) {
      AppendUtf8(kJIS0208_LEVEL2_AND_ADDITIONAL_KANJI[ptr - 4418], res.utf8);
    } else if (ptr >= 10744 && ptr - 10744 < kIBM_KANJI.size()) {
      AppendUtf8(kIBM_KANJI[ptr - 10744], res.utf8);
    } else if (ptr >= 8272 && ptr - 8272 < kIBM_KANJI.size()) {
      AppendUtf8(kIBM_KANJI[ptr - 8272], res.utf8);
    } else if (ptr >= 8836 && ptr <= 10715) {
      AppendUtf8(static_cast<uint32_t>(0xE000 - 8836 + ptr), res.utf8);
    } else if (auto s = Jis0208SymbolDecode(ptr)) {
      AppendUtf8(*s, res.utf8);
    } else if (auto r = Jis0208RangeDecode(ptr)) {
      AppendUtf8(*r, res.utf8);
    } else {
      res.hadErrors = true;
      AppendReplacement(res.utf8);
      if (trail < 0x80) --i;
    }
  }
  return res;
}

DecodeResult DecodeEucJp(std::string_view input) {
  DecodeResult res;
  size_t i = 0;
  const size_t n = input.size();
  while (i < n) {
    uint8_t b = static_cast<uint8_t>(input[i++]);
    if (b < 0x80) {
      res.utf8.push_back(static_cast<char>(b));
      continue;
    }
    if (b == 0x8E) {  // Half-width katakana
      if (i < n) {
        uint8_t t = static_cast<uint8_t>(input[i]);
        if (t >= 0xA1 && t <= 0xDF) {
          ++i;
          AppendUtf8(0xFF61U + (t - 0xA1U), res.utf8);
          continue;
        }
        if (t >= 0x80) ++i;
      }
      res.hadErrors = true;
      AppendReplacement(res.utf8);
      continue;
    }
    if (b == 0x8F) {  // JIS X 0212
      if (i + 1 < n) {
        uint8_t l = static_cast<uint8_t>(input[i]);
        uint8_t t = static_cast<uint8_t>(input[i + 1]);
        if (l >= 0xA1 && l <= 0xFE && t >= 0xA1 && t <= 0xFE) {
          i += 2;
          size_t ptr = static_cast<size_t>(l - 0xA1) * 94U + (t - 0xA1);
          if (ptr >= 1410 && ptr - 1410 < kJIS0212_KANJI.size()) {
            AppendUtf8(kJIS0212_KANJI[ptr - 1410], res.utf8);
          } else if (auto acc = Jis0212AccentedDecode(ptr)) {
            AppendUtf8(*acc, res.utf8);
          } else if (ptr >= 597 && ptr <= 607) {
            AppendUtf8(0x0402U + static_cast<uint32_t>(ptr - 597), res.utf8);
          } else if (ptr >= 645 && ptr <= 655) {
            AppendUtf8(0x0452U + static_cast<uint32_t>(ptr - 645), res.utf8);
          } else {
            res.hadErrors = true;
            AppendReplacement(res.utf8);
          }
          continue;
        }
      }
      res.hadErrors = true;
      AppendReplacement(res.utf8);
      continue;
    }
    if (b >= 0xA1 && b <= 0xFE && i < n) {
      uint8_t leadOff = static_cast<uint8_t>(b - 0xA1);
      uint8_t trail = static_cast<uint8_t>(input[i]);
      if (trail >= 0xA1 && trail <= 0xFE) {
        ++i;
        uint8_t trailOff = static_cast<uint8_t>(trail - 0xA1);
        if (leadOff == 0x03 && trailOff < 0x53) {
          AppendUtf8(0x3041U + trailOff, res.utf8);
        } else if (leadOff == 0x04 && trailOff < 0x56) {
          AppendUtf8(0x30A1U + trailOff, res.utf8);
        } else {
          size_t ptr = static_cast<size_t>(leadOff) * 94U + trailOff;
          if (ptr >= 1410 && ptr - 1410 < kJIS0208_LEVEL1_KANJI.size()) {
            AppendUtf8(kJIS0208_LEVEL1_KANJI[ptr - 1410], res.utf8);
          } else if (ptr >= 4418 && ptr - 4418 < kJIS0208_LEVEL2_AND_ADDITIONAL_KANJI.size()) {
            AppendUtf8(kJIS0208_LEVEL2_AND_ADDITIONAL_KANJI[ptr - 4418], res.utf8);
          } else if (ptr >= 8272 && ptr - 8272 < kIBM_KANJI.size()) {
            AppendUtf8(kIBM_KANJI[ptr - 8272], res.utf8);
          } else if (auto s = Jis0208SymbolDecode(ptr)) {
            AppendUtf8(*s, res.utf8);
          } else if (auto r = Jis0208RangeDecode(ptr)) {
            AppendUtf8(*r, res.utf8);
          } else {
            res.hadErrors = true;
            AppendReplacement(res.utf8);
          }
        }
        continue;
      }
      if (trail >= 0x80) ++i;
    }
    res.hadErrors = true;
    AppendReplacement(res.utf8);
  }
  return res;
}

DecodeResult DecodeIso2022Jp(std::string_view input) {
  enum class State { Ascii, Roman, Katakana, LeadByte };
  State state = State::Ascii;
  DecodeResult res;
  size_t i = 0;
  const size_t n = input.size();
  while (i < n) {
    uint8_t b = static_cast<uint8_t>(input[i++]);
    if (b == 0x1B && i + 1 < n) {
      uint8_t b1 = static_cast<uint8_t>(input[i]);
      uint8_t b2 = static_cast<uint8_t>(input[i + 1]);
      if (b1 == '(' && (b2 == 'B' || b2 == 'J' || b2 == 'I')) {
        state = (b2 == 'B') ? State::Ascii : (b2 == 'J' ? State::Roman : State::Katakana);
        i += 2;
        continue;
      }
      if (b1 == '$' && (b2 == '@' || b2 == 'B')) {
        state = State::LeadByte;
        i += 2;
        continue;
      }
      res.hadErrors = true;
      AppendReplacement(res.utf8);
      continue;
    }
    if (state == State::Ascii) {
      if (b < 0x80 && b != 0x0E && b != 0x0F) res.utf8.push_back(static_cast<char>(b));
      else { res.hadErrors = true; AppendReplacement(res.utf8); }
    } else if (state == State::Roman) {
      if (b == 0x5C) AppendUtf8(0x00A5, res.utf8);
      else if (b == 0x7E) AppendUtf8(0x203E, res.utf8);
      else if (b < 0x80 && b != 0x0E && b != 0x0F) res.utf8.push_back(static_cast<char>(b));
      else { res.hadErrors = true; AppendReplacement(res.utf8); }
    } else if (state == State::Katakana) {
      if (b >= 0x21 && b <= 0x5F) AppendUtf8(0xFF61U + (b - 0x21U), res.utf8);
      else { res.hadErrors = true; AppendReplacement(res.utf8); }
    } else {  // LeadByte (JIS X 0208)
      if (b >= 0x21 && b <= 0x7E && i < n) {
        uint8_t t = static_cast<uint8_t>(input[i++]);
        if (t >= 0x21 && t <= 0x7E) {
          size_t ptr = static_cast<size_t>(b - 0x21) * 94U + (t - 0x21);
          if (ptr >= 1410 && ptr - 1410 < kJIS0208_LEVEL1_KANJI.size()) {
            AppendUtf8(kJIS0208_LEVEL1_KANJI[ptr - 1410], res.utf8);
          } else if (ptr >= 4418 && ptr - 4418 < kJIS0208_LEVEL2_AND_ADDITIONAL_KANJI.size()) {
            AppendUtf8(kJIS0208_LEVEL2_AND_ADDITIONAL_KANJI[ptr - 4418], res.utf8);
          } else if (auto s = Jis0208SymbolDecode(ptr)) {
            AppendUtf8(*s, res.utf8);
          } else if (auto r = Jis0208RangeDecode(ptr)) {
            AppendUtf8(*r, res.utf8);
          } else {
            res.hadErrors = true;
            AppendReplacement(res.utf8);
          }
          continue;
        }
      }
      res.hadErrors = true;
      AppendReplacement(res.utf8);
    }
  }
  return res;
}

DecodeResult DecodeEucKr(std::string_view input) {
  DecodeResult res;
  size_t i = 0;
  const size_t n = input.size();
  while (i < n) {
    uint8_t b = static_cast<uint8_t>(input[i++]);
    if (b < 0x80) {
      res.utf8.push_back(static_cast<char>(b));
      continue;
    }
    if (b < 0x81 || b > 0xFE || i >= n) {
      res.hadErrors = true;
      AppendReplacement(res.utf8);
      continue;
    }
    uint8_t leadOff = static_cast<uint8_t>(b - 0x81);
    uint8_t byte = static_cast<uint8_t>(input[i++]);
    if (leadOff >= 0x20) {
      if (byte >= 0xA1 && byte <= 0xFE) {
        uint8_t trailOff = static_cast<uint8_t>(byte - 0xA1);
        size_t ksxPtr = static_cast<size_t>(leadOff - 0x20) * 94U + trailOff;
        if (ksxPtr >= 15U * 94U && ksxPtr - 15U * 94U < kKSX1001_HANGUL.size()) {
          AppendUtf8(kKSX1001_HANGUL[ksxPtr - 15U * 94U], res.utf8);
        } else if (ksxPtr < kKSX1001_SYMBOLS.size()) {
          AppendUtf8(kKSX1001_SYMBOLS[ksxPtr], res.utf8);
        } else if (ksxPtr >= 41U * 94U && ksxPtr - 41U * 94U < kKSX1001_HANJA.size()) {
          AppendUtf8(kKSX1001_HANJA[ksxPtr - 41U * 94U], res.utf8);
        } else if (leadOff == 0x27 && trailOff < kKSX1001_UPPERCASE.size() && kKSX1001_UPPERCASE[trailOff] != 0) {
          AppendUtf8(kKSX1001_UPPERCASE[trailOff], res.utf8);
        } else if (leadOff == 0x28 && trailOff < kKSX1001_LOWERCASE.size()) {
          AppendUtf8(kKSX1001_LOWERCASE[trailOff], res.utf8);
        } else if (leadOff == 0x25 && trailOff < kKSX1001_BOX.size()) {
          AppendUtf8(kKSX1001_BOX[trailOff], res.utf8);
        } else if (ksxPtr >= 2U * 94U && ksxPtr - 2U * 94U < 0x039FU) {
          uint16_t bmp = MapWithRanges(kKSX1001_OTHER_POINTERS.data(),
                                       kKSX1001_OTHER_UNSORTED_OFFSETS.data(),
                                       kKSX1001_OTHER_UNSORTED_OFFSETS.size(),
                                       static_cast<uint16_t>(ksxPtr - 2U * 94U));
          if (bmp < 0x80) { res.hadErrors = true; AppendReplacement(res.utf8); }
          else AppendUtf8(bmp, res.utf8);
        } else {
          res.hadErrors = true;
          AppendReplacement(res.utf8);
        }
      } else {
        uint8_t leftTrail = 0;
        bool ok = false;
        if (byte >= 0x81 && byte <= 0xA0) { leftTrail = static_cast<uint8_t>(byte - (12 + 0x41)); ok = true; }
        else if (byte >= 0x61 && byte <= 0x7A) { leftTrail = static_cast<uint8_t>(byte - (6 + 0x41)); ok = true; }
        else if (byte >= 0x41 && byte <= 0x5A) { leftTrail = static_cast<uint8_t>(byte - 0x41); ok = true; }
        if (ok) {
          size_t leftPtr = static_cast<size_t>(leadOff - 0x20) * 84U + leftTrail;
          if (leftPtr < (0x45 - 0x20) * 84U + 0x12U) {
            uint16_t bmp = MapWithRanges(kCP949_LEFT_HANGUL_POINTERS.data(),
                                         kCP949_LEFT_HANGUL_OFFSETS.data(),
                                         kCP949_LEFT_HANGUL_POINTERS.size(),
                                         static_cast<uint16_t>(leftPtr));
            AppendUtf8(bmp, res.utf8);
            continue;
          }
        }
        res.hadErrors = true;
        AppendReplacement(res.utf8);
        if (byte < 0x80) --i;
      }
    } else {
      uint8_t topTrail = 0;
      bool ok = false;
      if (byte >= 0x81 && byte <= 0xFE) { topTrail = static_cast<uint8_t>(byte - (12 + 0x41)); ok = true; }
      else if (byte >= 0x61 && byte <= 0x7A) { topTrail = static_cast<uint8_t>(byte - (6 + 0x41)); ok = true; }
      else if (byte >= 0x41 && byte <= 0x5A) { topTrail = static_cast<uint8_t>(byte - 0x41); ok = true; }
      if (ok) {
        size_t topPtr = static_cast<size_t>(leadOff) * 178U + topTrail;
        uint16_t bmp = MapWithRanges(kCP949_TOP_HANGUL_POINTERS.data(),
                                     kCP949_TOP_HANGUL_OFFSETS.data(),
                                     kCP949_TOP_HANGUL_POINTERS.size(),
                                     static_cast<uint16_t>(topPtr));
        AppendUtf8(bmp, res.utf8);
      } else {
        res.hadErrors = true;
        AppendReplacement(res.utf8);
        if (byte < 0x80) --i;
      }
    }
  }
  return res;
}

DecodeResult DecodeGb18030(std::string_view input) {
  DecodeResult res;
  size_t i = 0;
  const size_t n = input.size();
  while (i < n) {
    uint8_t first = static_cast<uint8_t>(input[i++]);
    if (first < 0x80) {
      res.utf8.push_back(static_cast<char>(first));
      continue;
    }
    if (first == 0x80) {
      AppendUtf8(0x20AC, res.utf8);
      continue;
    }
    if (first < 0x81 || first > 0xFE || i >= n) {
      res.hadErrors = true;
      AppendReplacement(res.utf8);
      continue;
    }
    uint8_t firstOff = static_cast<uint8_t>(first - 0x81);
    uint8_t second = static_cast<uint8_t>(input[i]);

    // 4-байтовая последовательность GB18030 (второй байт 0x30..0x39)
    if (second >= 0x30 && second <= 0x39) {
      if (i + 2 < n) {
        uint8_t third = static_cast<uint8_t>(input[i + 1]);
        uint8_t fourth = static_cast<uint8_t>(input[i + 2]);
        if (third >= 0x81 && third <= 0xFE && fourth >= 0x30 && fourth <= 0x39) {
          i += 3;
          size_t ptr = static_cast<size_t>(firstOff) * 12600U +
                       static_cast<size_t>(second - 0x30) * 1260U +
                       static_cast<size_t>(third - 0x81) * 10U +
                       static_cast<size_t>(fourth - 0x30);
          if (ptr <= 39419U) {
            if (ptr == 7457U) {
              AppendUtf8(0xE7C7, res.utf8);
            } else {
              uint16_t cp = MapWithRanges(kGB18030_RANGE_POINTERS.data(),
                                          kGB18030_RANGE_OFFSETS.data(),
                                          kGB18030_RANGE_POINTERS.size(),
                                          static_cast<uint16_t>(ptr));
              AppendUtf8(cp, res.utf8);
            }
          } else if (ptr >= 189000U && ptr <= 1237575U) {
            AppendUtf8(static_cast<uint32_t>(ptr - (189000U - 0x10000U)), res.utf8);
          } else {
            res.hadErrors = true;
            AppendReplacement(res.utf8);
          }
          continue;
        }
      }
      res.hadErrors = true;
      AppendReplacement(res.utf8);
      continue;
    }

    // 2-байтовая последовательность GBK / GB2312
    ++i;
    if (firstOff >= 0x20) {
      if (second >= 0xA1 && second <= 0xFE) {
        uint8_t trailOff = static_cast<uint8_t>(second - 0xA1);
        if (firstOff >= 0x2F && firstOff < 0x77) {
          size_t ptr = static_cast<size_t>(firstOff - 0x2F) * 94U + trailOff;
          AppendUtf8(kGB2312_HANZI[ptr], res.utf8);
        } else if (firstOff == 0x20) {
          AppendUtf8(kGB2312_SYMBOLS[trailOff], res.utf8);
        } else if (firstOff == 0x25 && trailOff >= 63 &&
                   static_cast<size_t>(trailOff - 63) < kGB2312_SYMBOLS_AFTER_GREEK.size()) {
          AppendUtf8(kGB2312_SYMBOLS_AFTER_GREEK[trailOff - 63], res.utf8);
        } else if (firstOff == 0x27 && trailOff < kGB2312_PINYIN.size()) {
          AppendUtf8(kGB2312_PINYIN[trailOff], res.utf8);
        } else if (firstOff > 0x76) {
          AppendUtf8(static_cast<uint32_t>(0xE234 + static_cast<size_t>(firstOff - 0x77) * 94U + trailOff),
                     res.utf8);
        } else {
          uint16_t ptr = static_cast<uint16_t>(static_cast<size_t>(firstOff - 0x21) * 94U + trailOff);
          AppendUtf8(MapWithRanges(kGB2312_OTHER_POINTERS.data(),
                                   kGB2312_OTHER_UNSORTED_OFFSETS.data(),
                                   kGB2312_OTHER_UNSORTED_OFFSETS.size(), ptr),
                     res.utf8);
        }
      } else {
        uint8_t trailOff = 0;
        if (second >= 0x40 && second <= 0x7E) trailOff = static_cast<uint8_t>(second - 0x40);
        else if (second >= 0x80 && second <= 0xA0) trailOff = static_cast<uint8_t>(second - 0x41);
        else {
          res.hadErrors = true;
          AppendReplacement(res.utf8);
          if (second < 0x80) --i;
          continue;
        }
        size_t leftPtr = static_cast<size_t>(firstOff - 0x20) * 96U + trailOff;
        if (leftPtr >= 9U * 96U && leftPtr - 9U * 96U < (0x7D - 0x29) * 96U - 5U) {
          AppendUtf8(MapWithRanges(kGBK_LEFT_IDEOGRAPH_POINTERS.data(),
                                   kGBK_LEFT_IDEOGRAPH_OFFSETS.data(),
                                   kGBK_LEFT_IDEOGRAPH_POINTERS.size(),
                                   static_cast<uint16_t>(leftPtr - 9U * 96U)),
                     res.utf8);
        } else if (leftPtr < 9U * 96U) {
          AppendUtf8(MapWithRanges(kGBK_OTHER_POINTERS.data(),
                                   kGBK_OTHER_UNSORTED_OFFSETS.data(),
                                   kGBK_OTHER_UNSORTED_OFFSETS.size(),
                                   static_cast<uint16_t>(leftPtr)),
                     res.utf8);
        } else {
          size_t botPtr = leftPtr - ((0x7D - 0x20) * 96U - 5U);
          if (botPtr < kGBK_BOTTOM.size()) AppendUtf8(kGBK_BOTTOM[botPtr], res.utf8);
          else { res.hadErrors = true; AppendReplacement(res.utf8); }
        }
      }
    } else {
      uint8_t trailOff = 0;
      if (second >= 0x40 && second <= 0x7E) trailOff = static_cast<uint8_t>(second - 0x40);
      else if (second >= 0x80 && second <= 0xFE) trailOff = static_cast<uint8_t>(second - 0x41);
      else {
        res.hadErrors = true;
        AppendReplacement(res.utf8);
        if (second < 0x80) --i;
        continue;
      }
      size_t ptr = static_cast<size_t>(firstOff) * 190U + trailOff;
      AppendUtf8(MapWithRanges(kGBK_TOP_IDEOGRAPH_POINTERS.data(),
                               kGBK_TOP_IDEOGRAPH_OFFSETS.data(),
                               kGBK_TOP_IDEOGRAPH_POINTERS.size(),
                               static_cast<uint16_t>(ptr)),
                 res.utf8);
    }
  }
  return res;
}

//-----------------------------------------------------------------------------
// Статические экземпляры всех 40 кодировок WHATWG
//-----------------------------------------------------------------------------

const Encoding gUtf8(EncodingId::Utf8, "UTF-8");
const Encoding gUtf16Le(EncodingId::Utf16Le, "UTF-16LE");
const Encoding gUtf16Be(EncodingId::Utf16Be, "UTF-16BE");
const Encoding gIbm866(EncodingId::Ibm866, "IBM866", 0);
const Encoding gIso8859_2(EncodingId::Iso8859_2, "ISO-8859-2", 1);
const Encoding gIso8859_3(EncodingId::Iso8859_3, "ISO-8859-3", 2);
const Encoding gIso8859_4(EncodingId::Iso8859_4, "ISO-8859-4", 3);
const Encoding gIso8859_5(EncodingId::Iso8859_5, "ISO-8859-5", 4);
const Encoding gIso8859_6(EncodingId::Iso8859_6, "ISO-8859-6", 5);
const Encoding gIso8859_7(EncodingId::Iso8859_7, "ISO-8859-7", 6);
const Encoding gIso8859_8(EncodingId::Iso8859_8, "ISO-8859-8", 7);
const Encoding gIso8859_8I(EncodingId::Iso8859_8I, "ISO-8859-8-I", 7);
const Encoding gIso8859_10(EncodingId::Iso8859_10, "ISO-8859-10", 8);
const Encoding gIso8859_13(EncodingId::Iso8859_13, "ISO-8859-13", 9);
const Encoding gIso8859_14(EncodingId::Iso8859_14, "ISO-8859-14", 10);
const Encoding gIso8859_15(EncodingId::Iso8859_15, "ISO-8859-15", 11);
const Encoding gIso8859_16(EncodingId::Iso8859_16, "ISO-8859-16", 12);
const Encoding gKoi8R(EncodingId::Koi8R, "KOI8-R", 13);
const Encoding gKoi8U(EncodingId::Koi8U, "KOI8-U", 14);
const Encoding gMacintosh(EncodingId::Macintosh, "macintosh", 15);
const Encoding gWindows874(EncodingId::Windows874, "windows-874", 16);
const Encoding gWindows1250(EncodingId::Windows1250, "windows-1250", 17);
const Encoding gWindows1251(EncodingId::Windows1251, "windows-1251", 18);
const Encoding gWindows1252(EncodingId::Windows1252, "windows-1252", 19);
const Encoding gWindows1253(EncodingId::Windows1253, "windows-1253", 20);
const Encoding gWindows1254(EncodingId::Windows1254, "windows-1254", 21);
const Encoding gWindows1255(EncodingId::Windows1255, "windows-1255", 22);
const Encoding gWindows1256(EncodingId::Windows1256, "windows-1256", 23);
const Encoding gWindows1257(EncodingId::Windows1257, "windows-1257", 24);
const Encoding gWindows1258(EncodingId::Windows1258, "windows-1258", 25);
const Encoding gXMacCyrillic(EncodingId::XMacCyrillic, "x-mac-cyrillic", 26);
const Encoding gBig5(EncodingId::Big5, "Big5");
const Encoding gShiftJis(EncodingId::ShiftJis, "Shift_JIS");
const Encoding gEucJp(EncodingId::EucJp, "EUC-JP");
const Encoding gIso2022Jp(EncodingId::Iso2022Jp, "ISO-2022-JP");
const Encoding gEucKr(EncodingId::EucKr, "EUC-KR");
const Encoding gGbk(EncodingId::Gbk, "GBK");
const Encoding gGb18030(EncodingId::Gb18030, "gb18030");
const Encoding gXUserDefined(EncodingId::XUserDefined, "x-user-defined");
const Encoding gReplacement(EncodingId::Replacement, "replacement");

}  // namespace

const Encoding* const kUtf8 = &gUtf8;
const Encoding* const kUtf16Le = &gUtf16Le;
const Encoding* const kUtf16Be = &gUtf16Be;
const Encoding* const kWindows1251 = &gWindows1251;
const Encoding* const kWindows1252 = &gWindows1252;
const Encoding* const kKoi8R = &gKoi8R;
const Encoding* const kKoi8U = &gKoi8U;
const Encoding* const kIbm866 = &gIbm866;
const Encoding* const kShiftJis = &gShiftJis;
const Encoding* const kEucJp = &gEucJp;
const Encoding* const kIso2022Jp = &gIso2022Jp;
const Encoding* const kEucKr = &gEucKr;
const Encoding* const kGbk = &gGbk;
const Encoding* const kGb18030 = &gGb18030;
const Encoding* const kBig5 = &gBig5;
const Encoding* const kReplacement = &gReplacement;

std::optional<std::pair<const Encoding*, size_t>> Encoding::forBom(
    std::string_view bytes) noexcept {
  if (bytes.size() >= 3 && static_cast<uint8_t>(bytes[0]) == 0xEF &&
      static_cast<uint8_t>(bytes[1]) == 0xBB &&
      static_cast<uint8_t>(bytes[2]) == 0xBF) {
    return std::make_pair(kUtf8, size_t{3});
  }
  if (bytes.size() >= 2 && static_cast<uint8_t>(bytes[0]) == 0xFF &&
      static_cast<uint8_t>(bytes[1]) == 0xFE) {
    return std::make_pair(kUtf16Le, size_t{2});
  }
  if (bytes.size() >= 2 && static_cast<uint8_t>(bytes[0]) == 0xFE &&
      static_cast<uint8_t>(bytes[1]) == 0xFF) {
    return std::make_pair(kUtf16Be, size_t{2});
  }
  return std::nullopt;
}

const Encoding* Encoding::outputEncoding() const noexcept {
  if (mId == EncodingId::Replacement || mId == EncodingId::Utf16Be ||
      mId == EncodingId::Utf16Le) {
    return kUtf8;
  }
  return this;
}

DecodeResult Encoding::decode(std::string_view input) const {
  if (auto bom = forBom(input)) {
    return bom->first->decodeWithoutBomHandling(input.substr(bom->second));
  }
  return decodeWithoutBomHandling(input);
}

DecodeResult Encoding::decodeWithoutBomHandling(std::string_view input) const {
  if (mSingleByteIndex >= 0) {
    return DecodeSingleByte(input, *kSingleByteTables[static_cast<size_t>(mSingleByteIndex)]);
  }
  switch (mId) {
    case EncodingId::Utf8: return DecodeUtf8(input);
    case EncodingId::Utf16Le: return DecodeUtf16(input, false);
    case EncodingId::Utf16Be: return DecodeUtf16(input, true);
    case EncodingId::Big5: return DecodeBig5(input);
    case EncodingId::ShiftJis: return DecodeShiftJis(input);
    case EncodingId::EucJp: return DecodeEucJp(input);
    case EncodingId::Iso2022Jp: return DecodeIso2022Jp(input);
    case EncodingId::EucKr: return DecodeEucKr(input);
    case EncodingId::Gbk:
    case EncodingId::Gb18030: return DecodeGb18030(input);
    case EncodingId::XUserDefined: {
      DecodeResult r;
      for (unsigned char c : input) {
        if (c < 0x80) r.utf8.push_back(static_cast<char>(c));
        else AppendUtf8(0xF780U + (c - 0x80U), r.utf8);
      }
      return r;
    }
    case EncodingId::Replacement: {
      DecodeResult r;
      if (!input.empty()) {
        r.hadErrors = true;
        AppendReplacement(r.utf8);
      }
      return r;
    }
    default:
      return DecodeUtf8(input);
  }
}

EncodeResult Encoding::encode(std::string_view utf8) const {
  const Encoding* outEnc = outputEncoding();
  EncodeResult res;
  if (outEnc->mId == EncodingId::Utf8) {
    res.bytes.assign(utf8);
    return res;
  }

  size_t pos = 0;
  uint32_t cp = 0;
  while (NextUtf8CodePoint(utf8, pos, cp)) {
    if (cp < 0x80) {
      res.bytes.push_back(static_cast<char>(cp));
      continue;
    }
    if (outEnc->mSingleByteIndex >= 0) {
      const auto& tab = *kSingleByteTables[static_cast<size_t>(outEnc->mSingleByteIndex)];
      bool found = false;
      if (cp <= 0xFFFF) {
        for (size_t i = 0; i < 128; ++i) {
          if (tab[i] == static_cast<uint16_t>(cp)) {
            res.bytes.push_back(static_cast<char>(0x80 + i));
            found = true;
            break;
          }
        }
      }
      if (!found) {
        res.hadUnmappable = true;
        AppendHtmlNumericRef(cp, res.bytes);
      }
      continue;
    }
    if (outEnc->mId == EncodingId::ShiftJis) {
      if (cp >= 0xFF61 && cp <= 0xFF9F) {
        res.bytes.push_back(static_cast<char>(0xA1 + (cp - 0xFF61)));
        continue;
      }
      if (cp >= 0x3041 && cp <= 0x3093) {
        res.bytes.push_back(static_cast<char>(0x82));
        res.bytes.push_back(static_cast<char>(0x9F + (cp - 0x3041)));
        continue;
      }
      if (cp >= 0x4E00 && cp - 0x4E00 < kJIS0208_KANJI_BYTES.size()) {
        auto pair = kJIS0208_KANJI_BYTES[cp - 0x4E00];
        if (pair[0] != 0 || pair[1] != 0) {
          res.bytes.push_back(static_cast<char>(pair[0] | 0x80));
          res.bytes.push_back(static_cast<char>(pair[1]));
          continue;
        }
      }
      res.hadUnmappable = true;
      AppendHtmlNumericRef(cp, res.bytes);
      continue;
    }
    if (outEnc->mId == EncodingId::EucKr) {
      if (cp >= 0xAC00 && cp - 0xAC00 < kCP949_HANGUL_BYTES.size()) {
        auto pair = kCP949_HANGUL_BYTES[cp - 0xAC00];
        res.bytes.push_back(static_cast<char>(pair[0]));
        res.bytes.push_back(static_cast<char>(pair[1]));
        continue;
      }
      if (cp >= 0x4E00 && cp - 0x4E00 < kKSX1001_UNIFIED_HANJA_BYTES.size()) {
        auto pair = kKSX1001_UNIFIED_HANJA_BYTES[cp - 0x4E00];
        if (pair[0] != 0 || pair[1] != 0) {
          res.bytes.push_back(static_cast<char>(pair[0]));
          res.bytes.push_back(static_cast<char>(pair[1]));
          continue;
        }
      }
      res.hadUnmappable = true;
      AppendHtmlNumericRef(cp, res.bytes);
      continue;
    }
    if (outEnc->mId == EncodingId::Big5) {
      if (cp >= 0x4E00 && cp - 0x4E00 < kBIG5_UNIFIED_IDEOGRAPH_BYTES.size()) {
        auto pair = kBIG5_UNIFIED_IDEOGRAPH_BYTES[cp - 0x4E00];
        if (pair[0] != 0 || pair[1] != 0) {
          res.bytes.push_back(static_cast<char>(pair[0]));
          res.bytes.push_back(static_cast<char>(pair[1]));
          continue;
        }
      }
      res.hadUnmappable = true;
      AppendHtmlNumericRef(cp, res.bytes);
      continue;
    }
    if (outEnc->mId == EncodingId::Gbk || outEnc->mId == EncodingId::Gb18030) {
      if (cp == 0x20AC) {
        res.bytes.push_back(static_cast<char>(0x80));
        continue;
      }
      if (cp >= 0x4E00 && cp - 0x4E00 < kGBK_HANZI_BYTES.size()) {
        auto pair = kGBK_HANZI_BYTES[cp - 0x4E00];
        if (pair[0] != 0 || pair[1] != 0) {
          res.bytes.push_back(static_cast<char>(pair[0]));
          res.bytes.push_back(static_cast<char>(pair[1]));
          continue;
        }
      }
      if (outEnc->mId == EncodingId::Gb18030) {
        size_t ptr = (cp >= 0x10000)
                         ? (static_cast<size_t>(cp) - 0x10000U + 189000U)
                         : (cp == 0xE7C7
                                ? 7457U
                                : static_cast<size_t>(MapWithRanges(
                                      kGB18030_RANGE_OFFSETS.data(),
                                      kGB18030_RANGE_POINTERS.data(),
                                      kGB18030_RANGE_OFFSETS.size(),
                                      static_cast<uint16_t>(cp))));
        uint8_t b1 = static_cast<uint8_t>(ptr / 12600U + 0x81U);
        ptr %= 12600U;
        uint8_t b2 = static_cast<uint8_t>(ptr / 1260U + 0x30U);
        ptr %= 1260U;
        uint8_t b3 = static_cast<uint8_t>(ptr / 10U + 0x81U);
        uint8_t b4 = static_cast<uint8_t>(ptr % 10U + 0x30U);
        res.bytes.push_back(static_cast<char>(b1));
        res.bytes.push_back(static_cast<char>(b2));
        res.bytes.push_back(static_cast<char>(b3));
        res.bytes.push_back(static_cast<char>(b4));
        continue;
      }
      res.hadUnmappable = true;
      AppendHtmlNumericRef(cp, res.bytes);
      continue;
    }
    if (outEnc->mId == EncodingId::XUserDefined) {
      if (cp >= 0xF780 && cp <= 0xF7FF) {
        res.bytes.push_back(static_cast<char>(0x80 + (cp - 0xF780)));
      } else {
        res.hadUnmappable = true;
        AppendHtmlNumericRef(cp, res.bytes);
      }
      continue;
    }
    res.hadUnmappable = true;
    AppendHtmlNumericRef(cp, res.bytes);
  }
  return res;
}

const Encoding* Encoding::forLabel(std::string_view label) noexcept {
  while (!label.empty() && (label.front() == ' ' || label.front() == '\t' ||
                            label.front() == '\n' || label.front() == '\r' ||
                            label.front() == '\f')) {
    label.remove_prefix(1);
  }
  while (!label.empty() && (label.back() == ' ' || label.back() == '\t' ||
                            label.back() == '\n' || label.back() == '\r' ||
                            label.back() == '\f')) {
    label.remove_suffix(1);
  }
  std::string lower;
  lower.reserve(label.size());
  for (unsigned char c : label) lower.push_back(static_cast<char>(std::tolower(c)));

  static const std::unordered_map<std::string, const Encoding*> kLabels = {
      {"unicode-1-1-utf-8", &gUtf8}, {"utf-8", &gUtf8}, {"utf8", &gUtf8},
      {"unicode11utf8", &gUtf8}, {"unicode20utf8", &gUtf8}, {"x-unicode20utf8", &gUtf8},
      {"866", &gIbm866}, {"cp866", &gIbm866}, {"csibm866", &gIbm866}, {"ibm866", &gIbm866},
      {"csisolatin2", &gIso8859_2}, {"iso-8859-2", &gIso8859_2}, {"iso8859-2", &gIso8859_2},
      {"iso88592", &gIso8859_2}, {"iso_8859-2", &gIso8859_2}, {"l2", &gIso8859_2}, {"latin2", &gIso8859_2},
      {"csisolatin3", &gIso8859_3}, {"iso-8859-3", &gIso8859_3}, {"iso8859-3", &gIso8859_3}, {"l3", &gIso8859_3}, {"latin3", &gIso8859_3},
      {"csisolatin4", &gIso8859_4}, {"iso-8859-4", &gIso8859_4}, {"iso8859-4", &gIso8859_4}, {"l4", &gIso8859_4}, {"latin4", &gIso8859_4},
      {"csisolatincyrillic", &gIso8859_5}, {"cyrillic", &gIso8859_5}, {"iso-8859-5", &gIso8859_5}, {"iso8859-5", &gIso8859_5}, {"iso88595", &gIso8859_5},
      {"arabic", &gIso8859_6}, {"asmo-708", &gIso8859_6}, {"iso-8859-6", &gIso8859_6}, {"iso8859-6", &gIso8859_6},
      {"ecma-118", &gIso8859_7}, {"greek", &gIso8859_7}, {"greek8", &gIso8859_7}, {"iso-8859-7", &gIso8859_7},
      {"hebrew", &gIso8859_8}, {"iso-8859-8", &gIso8859_8}, {"visual", &gIso8859_8},
      {"csiso88598i", &gIso8859_8I}, {"iso-8859-8-i", &gIso8859_8I}, {"logical", &gIso8859_8I},
      {"iso-8859-10", &gIso8859_10}, {"l6", &gIso8859_10}, {"latin6", &gIso8859_10},
      {"iso-8859-13", &gIso8859_13}, {"iso8859-13", &gIso8859_13},
      {"iso-8859-14", &gIso8859_14}, {"iso8859-14", &gIso8859_14},
      {"csisolatin9", &gIso8859_15}, {"iso-8859-15", &gIso8859_15}, {"l9", &gIso8859_15},
      {"iso-8859-16", &gIso8859_16},
      {"cskoi8r", &gKoi8R}, {"koi", &gKoi8R}, {"koi8", &gKoi8R}, {"koi8-r", &gKoi8R}, {"koi8_r", &gKoi8R},
      {"koi8-ru", &gKoi8U}, {"koi8-u", &gKoi8U},
      {"csmacintosh", &gMacintosh}, {"mac", &gMacintosh}, {"macintosh", &gMacintosh}, {"x-mac-roman", &gMacintosh},
      {"dos-874", &gWindows874}, {"iso-8859-11", &gWindows874}, {"tis-620", &gWindows874}, {"windows-874", &gWindows874},
      {"cp1250", &gWindows1250}, {"windows-1250", &gWindows1250}, {"x-cp1250", &gWindows1250},
      {"cp1251", &gWindows1251}, {"windows-1251", &gWindows1251}, {"x-cp1251", &gWindows1251},
      {"ansi_x3.4-1968", &gWindows1252}, {"ascii", &gWindows1252}, {"cp1252", &gWindows1252},
      {"cp819", &gWindows1252}, {"iso-8859-1", &gWindows1252}, {"iso8859-1", &gWindows1252},
      {"iso88591", &gWindows1252}, {"l1", &gWindows1252}, {"latin1", &gWindows1252},
      {"us-ascii", &gWindows1252}, {"windows-1252", &gWindows1252}, {"x-cp1252", &gWindows1252},
      {"cp1253", &gWindows1253}, {"windows-1253", &gWindows1253}, {"x-cp1253", &gWindows1253},
      {"cp1254", &gWindows1254}, {"iso-8859-9", &gWindows1254}, {"l5", &gWindows1254}, {"latin5", &gWindows1254}, {"windows-1254", &gWindows1254},
      {"cp1255", &gWindows1255}, {"windows-1255", &gWindows1255}, {"x-cp1255", &gWindows1255},
      {"cp1256", &gWindows1256}, {"windows-1256", &gWindows1256}, {"x-cp1256", &gWindows1256},
      {"cp1257", &gWindows1257}, {"windows-1257", &gWindows1257}, {"x-cp1257", &gWindows1257},
      {"cp1258", &gWindows1258}, {"windows-1258", &gWindows1258}, {"x-cp1258", &gWindows1258},
      {"x-mac-cyrillic", &gXMacCyrillic}, {"x-mac-ukrainian", &gXMacCyrillic},
      {"chinese", &gGbk}, {"csgb2312", &gGbk}, {"csiso58gb231280", &gGbk}, {"gb2312", &gGbk},
      {"gb_2312", &gGbk}, {"gb_2312-80", &gGbk}, {"gbk", &gGbk}, {"x-gbk", &gGbk},
      {"gb18030", &gGb18030},
      {"big5", &gBig5}, {"big5-hkscs", &gBig5}, {"cn-big5", &gBig5}, {"csbig5", &gBig5}, {"x-x-big5", &gBig5},
      {"cseucpkdfmtjapanese", &gEucJp}, {"euc-jp", &gEucJp}, {"x-euc-jp", &gEucJp},
      {"csiso2022jp", &gIso2022Jp}, {"iso-2022-jp", &gIso2022Jp},
      {"csshiftjis", &gShiftJis}, {"ms932", &gShiftJis}, {"ms_kanji", &gShiftJis},
      {"shift-jis", &gShiftJis}, {"shift_jis", &gShiftJis}, {"sjis", &gShiftJis}, {"windows-31j", &gShiftJis}, {"x-sjis", &gShiftJis},
      {"cseuckr", &gEucKr}, {"csksc56011987", &gEucKr}, {"euc-kr", &gEucKr},
      {"korean", &gEucKr}, {"ks_c_5601-1987", &gEucKr}, {"ksc5601", &gEucKr}, {"windows-949", &gEucKr},
      {"csiso2022kr", &gReplacement}, {"hz-gb-2312", &gReplacement}, {"iso-2022-cn", &gReplacement},
      {"iso-2022-cn-ext", &gReplacement}, {"iso-2022-kr", &gReplacement}, {"replacement", &gReplacement},
      {"unicodefffe", &gUtf16Be}, {"utf-16be", &gUtf16Be},
      {"csunicode", &gUtf16Le}, {"iso-10646-ucs-2", &gUtf16Le}, {"ucs-2", &gUtf16Le},
      {"unicode", &gUtf16Le}, {"unicodefeff", &gUtf16Le}, {"utf-16", &gUtf16Le}, {"utf-16le", &gUtf16Le},
      {"x-user-defined", &gXUserDefined},
  };
  auto it = kLabels.find(lower);
  return it != kLabels.end() ? it->second : nullptr;
}

bool IsValidUtf8(std::string_view bytes) noexcept {
  return !DecodeUtf8(bytes).hadErrors;
}

}  // namespace platform::encoding
