/* MPL 2.0 / Apache-2.0 / MIT — platform/encoding/data_tables.hpp
 *
 * Точные таблицы кодировок WHATWG, перенесённые из upstream крейта Firefox
 * `third_party/rust/encoding_rs/src/data.rs` (сгенерированы из WHATWG indexes.json).
 *
 * Все 27 однобайтовых таблиц (128 записей для 0x80..0xFF) и все 51 таблица CJK
 * (Big5, JIS0208, JIS0212, EUC-KR/CP949/KSX1001, GB18030/GBK/GB2312)
 * сохранены побитово идентичными оригиналу.
 */

#pragma once

#include <array>
#include <cstdint>

namespace platform::encoding::data {

// Константы размеров и индексации однобайтовых таблиц
inline constexpr uint16_t kSingleByteTableIndexXMacCyrillic = 26;
inline constexpr uint16_t kSingleByteTableCount = 27;

// Структура всех 27 однобайтовых таблиц WHATWG
struct SingleByteData {

  std::array<uint16_t, 128> ibm866{};
  std::array<uint16_t, 128> iso_8859_2{};
  std::array<uint16_t, 128> iso_8859_3{};
  std::array<uint16_t, 128> iso_8859_4{};
  std::array<uint16_t, 128> iso_8859_5{};
  std::array<uint16_t, 128> iso_8859_6{};
  std::array<uint16_t, 128> iso_8859_7{};
  std::array<uint16_t, 128> iso_8859_8{};
  std::array<uint16_t, 128> iso_8859_10{};
  std::array<uint16_t, 128> iso_8859_13{};
  std::array<uint16_t, 128> iso_8859_14{};
  std::array<uint16_t, 128> iso_8859_15{};
  std::array<uint16_t, 128> iso_8859_16{};
  std::array<uint16_t, 128> koi8_r{};
  std::array<uint16_t, 128> koi8_u{};
  std::array<uint16_t, 128> macintosh{};
  std::array<uint16_t, 128> windows_874{};
  std::array<uint16_t, 128> windows_1250{};
  std::array<uint16_t, 128> windows_1251{};
  std::array<uint16_t, 128> windows_1252{};
  std::array<uint16_t, 128> windows_1253{};
  std::array<uint16_t, 128> windows_1254{};
  std::array<uint16_t, 128> windows_1255{};
  std::array<uint16_t, 128> windows_1256{};
  std::array<uint16_t, 128> windows_1257{};
  std::array<uint16_t, 128> windows_1258{};
  std::array<uint16_t, 128> x_mac_cyrillic{};
};

// Единая таблица однобайтовых кодировок
extern const SingleByteData kSingleByteData;

// Индексная таблица указателей на все 27 однобайтовых таблиц
extern const std::array<const std::array<uint16_t, 128>*, kSingleByteTableCount> kSingleByteTables;

// Таблица BIG5_ASTRALNESS (размер: 589)
extern const std::array<uint32_t, 589> kBIG5_ASTRALNESS;
// Таблица BIG5_LOW_BITS (размер: 18840)
extern const std::array<uint16_t, 18840> kBIG5_LOW_BITS;
// Таблица BIG5_LEVEL1_HANZI_CODE_POINTS (размер: 5406)
extern const std::array<uint16_t, 5406> kBIG5_LEVEL1_HANZI_CODE_POINTS;
// Таблица BIG5_LEVEL1_HANZI_BYTES (размер: 5406)
extern const std::array<std::array<uint8_t, 2>, 5406> kBIG5_LEVEL1_HANZI_BYTES;
// Таблица BIG5_UNIFIED_IDEOGRAPH_BYTES (размер: 20940)
extern const std::array<std::array<uint8_t, 2>, 20940> kBIG5_UNIFIED_IDEOGRAPH_BYTES;
// Таблица JIS0208_LEVEL1_KANJI (размер: 2965)
extern const std::array<uint16_t, 2965> kJIS0208_LEVEL1_KANJI;
// Таблица JIS0208_LEVEL2_AND_ADDITIONAL_KANJI (размер: 3390)
extern const std::array<uint16_t, 3390> kJIS0208_LEVEL2_AND_ADDITIONAL_KANJI;
// Таблица IBM_KANJI (размер: 360)
extern const std::array<uint16_t, 360> kIBM_KANJI;
// Таблица JIS0208_SYMBOLS (размер: 240)
extern const std::array<uint16_t, 240> kJIS0208_SYMBOLS;
// Таблица JIS0208_SYMBOL_TRIPLES (размер: 33)
extern const std::array<uint16_t, 33> kJIS0208_SYMBOL_TRIPLES;
// Таблица JIS0208_RANGE_TRIPLES (размер: 54)
extern const std::array<uint16_t, 54> kJIS0208_RANGE_TRIPLES;
// Таблица JIS0208_LEVEL1_KANJI_CODE_POINTS (размер: 2965)
extern const std::array<uint16_t, 2965> kJIS0208_LEVEL1_KANJI_CODE_POINTS;
// Таблица JIS0208_LEVEL1_KANJI_SHIFT_JIS_BYTES (размер: 2965)
extern const std::array<std::array<uint8_t, 2>, 2965> kJIS0208_LEVEL1_KANJI_SHIFT_JIS_BYTES;
// Таблица JIS0208_KANJI_BYTES (размер: 20897)
extern const std::array<std::array<uint8_t, 2>, 20897> kJIS0208_KANJI_BYTES;
// Таблица ISO_2022_JP_HALF_WIDTH_TRAIL (размер: 63)
extern const std::array<uint8_t, 63> kISO_2022_JP_HALF_WIDTH_TRAIL;
// Таблица CP949_TOP_HANGUL_POINTERS (размер: 1079)
extern const std::array<uint16_t, 1079> kCP949_TOP_HANGUL_POINTERS;
// Таблица CP949_TOP_HANGUL_OFFSETS (размер: 1079)
extern const std::array<uint16_t, 1079> kCP949_TOP_HANGUL_OFFSETS;
// Таблица CP949_LEFT_HANGUL_POINTERS (размер: 535)
extern const std::array<uint16_t, 535> kCP949_LEFT_HANGUL_POINTERS;
// Таблица CP949_LEFT_HANGUL_OFFSETS (размер: 535)
extern const std::array<uint16_t, 535> kCP949_LEFT_HANGUL_OFFSETS;
// Таблица KSX1001_HANGUL (размер: 2350)
extern const std::array<uint16_t, 2350> kKSX1001_HANGUL;
// Таблица KSX1001_HANJA (размер: 4888)
extern const std::array<uint16_t, 4888> kKSX1001_HANJA;
// Таблица KSX1001_SYMBOLS (размер: 165)
extern const std::array<uint16_t, 165> kKSX1001_SYMBOLS;
// Таблица KSX1001_UPPERCASE (размер: 15)
extern const std::array<uint16_t, 15> kKSX1001_UPPERCASE;
// Таблица KSX1001_LOWERCASE (размер: 16)
extern const std::array<uint16_t, 16> kKSX1001_LOWERCASE;
// Таблица KSX1001_BOX (размер: 68)
extern const std::array<uint16_t, 68> kKSX1001_BOX;
// Таблица KSX1001_OTHER_POINTERS (размер: 78)
extern const std::array<uint16_t, 78> kKSX1001_OTHER_POINTERS;
// Таблица KSX1001_OTHER_UNSORTED_OFFSETS (размер: 77)
extern const std::array<uint16_t, 77> kKSX1001_OTHER_UNSORTED_OFFSETS;
// Таблица CP949_HANGUL_BYTES (размер: 11172)
extern const std::array<std::array<uint8_t, 2>, 11172> kCP949_HANGUL_BYTES;
// Таблица KSX1001_UNIFIED_HANJA_BYTES (размер: 20893)
extern const std::array<std::array<uint8_t, 2>, 20893> kKSX1001_UNIFIED_HANJA_BYTES;
// Таблица KSX1001_COMPATIBILITY_HANJA_BYTES (размер: 268)
extern const std::array<std::array<uint8_t, 2>, 268> kKSX1001_COMPATIBILITY_HANJA_BYTES;
// Таблица JIS0212_KANJI (размер: 5801)
extern const std::array<uint16_t, 5801> kJIS0212_KANJI;
// Таблица JIS0212_ACCENTED (размер: 255)
extern const std::array<uint16_t, 255> kJIS0212_ACCENTED;
// Таблица JIS0212_ACCENTED_TRIPLES (размер: 33)
extern const std::array<uint16_t, 33> kJIS0212_ACCENTED_TRIPLES;
// Таблица GBK_TOP_IDEOGRAPH_POINTERS (размер: 1916)
extern const std::array<uint16_t, 1916> kGBK_TOP_IDEOGRAPH_POINTERS;
// Таблица GBK_TOP_IDEOGRAPH_OFFSETS (размер: 1916)
extern const std::array<uint16_t, 1916> kGBK_TOP_IDEOGRAPH_OFFSETS;
// Таблица GBK_LEFT_IDEOGRAPH_POINTERS (размер: 1627)
extern const std::array<uint16_t, 1627> kGBK_LEFT_IDEOGRAPH_POINTERS;
// Таблица GBK_LEFT_IDEOGRAPH_OFFSETS (размер: 1627)
extern const std::array<uint16_t, 1627> kGBK_LEFT_IDEOGRAPH_OFFSETS;
// Таблица GBK_OTHER_POINTERS (размер: 60)
extern const std::array<uint16_t, 60> kGBK_OTHER_POINTERS;
// Таблица GBK_OTHER_UNSORTED_OFFSETS (размер: 59)
extern const std::array<uint16_t, 59> kGBK_OTHER_UNSORTED_OFFSETS;
// Таблица GBK_BOTTOM (размер: 101)
extern const std::array<uint16_t, 101> kGBK_BOTTOM;
// Таблица GB2312_HANZI (размер: 6768)
extern const std::array<uint16_t, 6768> kGB2312_HANZI;
// Таблица GB2312_SYMBOLS (размер: 94)
extern const std::array<uint16_t, 94> kGB2312_SYMBOLS;
// Таблица GB2312_SYMBOLS_AFTER_GREEK (размер: 22)
extern const std::array<uint16_t, 22> kGB2312_SYMBOLS_AFTER_GREEK;
// Таблица GB2312_PINYIN (размер: 32)
extern const std::array<uint16_t, 32> kGB2312_PINYIN;
// Таблица GB2312_OTHER_POINTERS (размер: 47)
extern const std::array<uint16_t, 47> kGB2312_OTHER_POINTERS;
// Таблица GB2312_OTHER_UNSORTED_OFFSETS (размер: 46)
extern const std::array<uint16_t, 46> kGB2312_OTHER_UNSORTED_OFFSETS;
// Таблица GB18030_RANGE_POINTERS (размер: 206)
extern const std::array<uint16_t, 206> kGB18030_RANGE_POINTERS;
// Таблица GB18030_RANGE_OFFSETS (размер: 206)
extern const std::array<uint16_t, 206> kGB18030_RANGE_OFFSETS;
// Таблица GB2312_LEVEL1_HANZI_CODE_POINTS (размер: 3755)
extern const std::array<uint16_t, 3755> kGB2312_LEVEL1_HANZI_CODE_POINTS;
// Таблица GB2312_LEVEL1_HANZI_BYTES (размер: 3755)
extern const std::array<std::array<uint8_t, 2>, 3755> kGB2312_LEVEL1_HANZI_BYTES;
// Таблица GBK_HANZI_BYTES (размер: 20903)
extern const std::array<std::array<uint8_t, 2>, 20903> kGBK_HANZI_BYTES;

}  // namespace platform::encoding::data
