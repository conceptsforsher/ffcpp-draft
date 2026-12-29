/* MPL 2.0 - platform/encoding/encoding_rs
 *
 * Полноценный перевод на C++20 библиотеки кодировок WHATWG `encoding_rs`
 * из Mozilla Firefox (`third_party/rust/encoding_rs/src/`):
 *   - все 39 кодировок стандарта WHATWG Encoding Standard (27 однобайтовых,
 *     UTF-8, UTF-16LE, UTF-16BE, Big5, Shift_JIS, EUC-JP, ISO-2022-JP,
 *     EUC-KR, GBK, GB18030, x-user-defined, replacement)
 *   - побитово идентичные таблицы из `data_tables.hpp`
 *   - распознавание меток `ForLabel` (все псевдонимы WHATWG) и BOM (`ForBom`)
 *   - декодирование в UTF-8 и кодирование из UTF-8 с учётом непредставимых
 *     символов (HTML numeric character references или замена)
 */
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace platform::encoding {

enum class EncodingId : uint8_t {
  Utf8 = 0,
  Utf16Le,
  Utf16Be,
  Ibm866,
  Iso8859_2,
  Iso8859_3,
  Iso8859_4,
  Iso8859_5,
  Iso8859_6,
  Iso8859_7,
  Iso8859_8,
  Iso8859_8I,
  Iso8859_10,
  Iso8859_13,
  Iso8859_14,
  Iso8859_15,
  Iso8859_16,
  Koi8R,
  Koi8U,
  Macintosh,
  Windows874,
  Windows1250,
  Windows1251,
  Windows1252,
  Windows1253,
  Windows1254,
  Windows1255,
  Windows1256,
  Windows1257,
  Windows1258,
  XMacCyrillic,
  Big5,
  ShiftJis,
  EucJp,
  Iso2022Jp,
  EucKr,
  Gbk,
  Gb18030,
  XUserDefined,
  Replacement,
};

struct DecodeResult {
  std::string utf8;
  bool hadErrors{false};
};

struct EncodeResult {
  std::string bytes;
  bool hadUnmappable{false};
};

class Encoding {
 public:
  constexpr Encoding(EncodingId id, const char* canonicalName,
                     int8_t singleByteIndex = -1) noexcept
      : mId(id), mName(canonicalName), mSingleByteIndex(singleByteIndex) {}

  EncodingId id() const noexcept { return mId; }
  std::string_view name() const noexcept { return mName; }
  bool isAsciiCompatible() const noexcept {
    return mId != EncodingId::Utf16Le && mId != EncodingId::Utf16Be &&
           mId != EncodingId::Iso2022Jp && mId != EncodingId::Replacement;
  }
  bool isSingleByte() const noexcept { return mSingleByteIndex >= 0; }

  // Полное декодирование потока байт -> UTF-8 (с удалением BOM, как Encoding::decode).
  DecodeResult decode(std::string_view input) const;

  // Декодирование без обработки BOM (как Encoding::decode_without_bom_handling).
  DecodeResult decodeWithoutBomHandling(std::string_view input) const;

  // Кодирование UTF-8 -> целевая кодировка (непредставимые -> &#dec; HTML-сущность по WHATWG).
  EncodeResult encode(std::string_view utf8) const;

  // Поиск кодировки по метке WHATWG (регистронезависимо с обрезкой ASCII-пробелов).
  static const Encoding* forLabel(std::string_view label) noexcept;

  // Определение кодировки по BOM (возвращает пару {Encoding*, bomByteLength}).
  static std::optional<std::pair<const Encoding*, size_t>> forBom(
      std::string_view bytes) noexcept;

  // Возвращает выходную кодировку по WHATWG §4.2 (например UTF-16 -> UTF-8).
  const Encoding* outputEncoding() const noexcept;

 private:
  EncodingId mId;
  const char* mName;
  int8_t mSingleByteIndex;
};

// Именованные константы кодировок (аналог encoding_rs::UTF_8, WINDOWS_1252 и т.д.).
extern const Encoding* const kUtf8;
extern const Encoding* const kUtf16Le;
extern const Encoding* const kUtf16Be;
extern const Encoding* const kWindows1251;
extern const Encoding* const kWindows1252;
extern const Encoding* const kKoi8R;
extern const Encoding* const kKoi8U;
extern const Encoding* const kIbm866;
extern const Encoding* const kShiftJis;
extern const Encoding* const kEucJp;
extern const Encoding* const kIso2022Jp;
extern const Encoding* const kEucKr;
extern const Encoding* const kGbk;
extern const Encoding* const kGb18030;
extern const Encoding* const kBig5;
extern const Encoding* const kReplacement;

// Утилита валидации UTF-8 (аналог encoding_rs::utf_8).
bool IsValidUtf8(std::string_view bytes) noexcept;

}  // namespace platform::encoding
