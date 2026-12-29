/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "network/http/http_header_array.hpp"

namespace network::http::hpack {

// Размер служебных накладных расходов на запись динамической таблицы HPACK
// по RFC 7541 §4.1: 32 байта + длина имени + длина значения.
inline constexpr uint32_t kEntryOverhead = 32;
// Размер таблицы по умолчанию (RFC 7541 §4.2 / HTTP/2 SETTINGS_HEADER_TABLE_SIZE).
inline constexpr uint32_t kDefaultTableSize = 4096;
// Количество записей в статической таблице (RFC 7541 Приложение A).
inline constexpr size_t kStaticTableSize = 61;

struct HeaderEntry {
  std::string name;
  std::string value;

  uint32_t Size() const noexcept {
    return static_cast<uint32_t>(name.size() + value.size() + kEntryOverhead);
  }
};

// Статическая таблица RFC 7541 Приложение A (61 запись, индексы 1..61).
const std::array<std::pair<std::string_view, std::string_view>, kStaticTableSize>&
StaticTable() noexcept;

// Вычисление размера одной записи динамической таблицы по RFC 7541 §4.1.
uint32_t EntrySize(std::string_view name, std::string_view value) noexcept;

// Кодек префиксных целых чисел RFC 7541 §5.1.
void EncodeInteger(uint8_t prefixBits, uint64_t value, std::string& out);
bool DecodeInteger(const uint8_t* data, size_t size, size_t& offset,
                   uint8_t prefixBits, uint64_t& out) noexcept;

// Кодек Хаффмана RFC 7541 §5.2 и Приложение B (все 257 символов 0..255 + EOS).
size_t HuffmanEncodedLength(std::string_view input) noexcept;
std::string HuffmanEncode(std::string_view input);
bool HuffmanDecode(const uint8_t* data, size_t size, std::string& out);
bool HuffmanDecode(std::string_view input, std::string& out);

// Динамическая таблица HPACK (RFC 7541 §2.3.2, §4).
class DynamicTable {
 public:
  explicit DynamicTable(
      uint32_t maxSize = kDefaultTableSize) noexcept;

  // Установка максимального размера таблицы (например, из SETTINGS).
  void SetMaxSize(uint32_t maxSize) noexcept;
  uint32_t MaxSize() const noexcept { return mMaxSize; }
  uint32_t CurrentSize() const noexcept { return mCurrentSize; }
  size_t Count() const noexcept { return mEntries.size(); }

  // Вставка новой записи в начало (индекс 62) с вытеснением по правилам
  // RFC 7541 §4.4. Если размер записи > MaxSize(), таблица очищается и запись
  // не добавляется.
  bool Add(std::string_view name, std::string_view value);

  void Clear() noexcept;

  // Поиск по 1-базному индексу RFC 7541 (1..61 статика, 62+ динамика).
  bool GetEntry(uint64_t index1Based, std::string_view& name,
                std::string_view& value) const noexcept;

  // Получение записи только из динамической таблицы (0 = самая свежая).
  const HeaderEntry& DynamicAt(size_t i) const noexcept { return mEntries[i]; }

 private:
  uint32_t mMaxSize{kDefaultTableSize};
  uint32_t mCurrentSize{0};
  std::deque<HeaderEntry> mEntries;
};

// Кодировщик HPACK (трансляция Http2Compressor из Http2Compression.cpp с полным
// соответствием RFC 7541).
class HpackEncoder {
 public:
  explicit HpackEncoder(uint32_t maxTableSize = kDefaultTableSize);

  // Установка максимального размера таблицы (со стороны нашего декодера,
  // влияет на SETTINGS_HEADER_TABLE_SIZE). Изменение вызовет отправку
  // инструкции Dynamic Table Size Update в начале следующего блока.
  void SetMaxTableSize(uint32_t maxTableSize) noexcept;
  uint32_t MaxTableSize() const noexcept { return mTable.MaxSize(); }
  const DynamicTable& Table() const noexcept { return mTable; }

  // Принудительно задать максимальный размер таблицы (из SETTINGS пира, если
  // это ограничение декодера); действует как верхняя граница.
  void SetAllowedTableSize(uint32_t maxAllowedSize) noexcept;

  // Управление использованием Хаффмана (по умолчанию включён, как в Gecko).
  void SetUseHuffman(bool enabled) noexcept { mUseHuffman = enabled; }
  bool UseHuffman() const noexcept { return mUseHuffman; }

  // Кодирование одной пары заголовков в out:
  //  - exact match -> Indexed Header Field (0x80)
  //  - neverIndex -> Literal Never Indexed (0x10)
  //  - noIndex / entry > maxSize / maxTableSize < 128 -> Literal Without Indexing (0x00)
  //  - иначе -> Literal With Incremental Indexing (0x40) + добавление в таблицу
  void EncodeHeader(std::string_view name, std::string_view value,
                    std::string& out, bool noIndex = false,
                    bool neverIndex = false);

  // Кодирование списка заголовков в новый блок out (сбрасывает out, при
  // необходимости пишет Dynamic Table Size Update).
  void EncodeHeaderBlock(
      const std::vector<std::pair<std::string_view, std::string_view>>& headers,
      std::string& out);

  // Кодирование блока в HTTP/1.1 формате ("Name: Value\r\n...") с
  // псевдо-заголовками Gecko (:method, :path, :authority, :scheme).
  // Полный аналог Http2Compressor::EncodeHeaderBlock.
  void EncodeHttpRequestBlock(std::string_view flatHttpHeaders,
                              std::string_view method, std::string_view path,
                              std::string_view host, std::string_view scheme,
                              std::string_view protocol,
                              bool simpleConnectForm, std::string& out,
                              bool addTEHeader = true);

  // Явная отправка Dynamic Table Size Update (001xxxxx).
  void EncodeTableSizeUpdate(uint32_t newSize, std::string& out);

  int64_t ParsedContentLength() const noexcept { return mParsedContentLength; }

 private:
  enum class OutputMode : uint8_t {
    kNeverIndexedLiteral,
    kPlainLiteral,
    kIndexedLiteral,
    kIndex,
  };

  void DoOutput(OutputMode mode, std::string_view name, std::string_view value,
                uint32_t index1Based, std::string& out);
  void AppendString(std::string_view s, std::string& out);
  void ProcessHeader(std::string_view name, std::string_view value,
                     bool noLocalIndex, bool neverIndex, std::string& out);

  DynamicTable mTable;
  uint32_t mMaxAllowedTableSize{kDefaultTableSize};
  bool mPendingTableUpdate{false};
  uint32_t mLowestPendingSize{0};
  bool mUseHuffman{true};
  int64_t mParsedContentLength{-1};
};

// Декодировщик HPACK (трансляция Http2Decompressor из Http2Compression.cpp).
class HpackDecoder {
 public:
  explicit HpackDecoder(uint32_t maxTableSize = kDefaultTableSize,
                        uint32_t maxHeaderListSize = 0);

  // Установка максимального допустимого размера таблицы (что мы объявили
  // через SETTINGS_HEADER_TABLE_SIZE). При получении Dynamic Table Size Update
  // со значением больше лимита возвращается ошибка.
  void SetMaxAllowedTableSize(uint32_t maxAllowed) noexcept;
  uint32_t MaxAllowedTableSize() const noexcept { return mMaxAllowedTableSize; }
  uint32_t CurrentTableSize() const noexcept { return mTable.MaxSize(); }

  // Ограничение декодированного размера списка заголовков (RFC 7541 §6.6).
  void SetMaxHeaderListSize(uint32_t maxSize) noexcept { mMaxHeaderListSize = maxSize; }

  const DynamicTable& Table() const noexcept { return mTable; }
  void Clear() noexcept { mTable.Clear(); }

  struct DecodedHeader {
    std::string name;
    std::string value;
  };

  struct DecodeResult {
    std::vector<DecodedHeader> headers;
    uint32_t headerListSize{0};
    bool streamError{false};       // ошибка уровня потока (например, illegal value)
    bool compressionError{false};  // фатальная ошибка сжатия сессии
    bool connectionBasedAuth{false};
    std::string status;
    std::string host;
    std::string scheme;
    std::string path;
    std::string method;
    std::string protocol;
  };

  // Полное декодирование блока заголовков HPACK (RFC 7541 §6).
  [[nodiscard]] bool DecodeHeaderBlock(const uint8_t* data, size_t size,
                                       DecodeResult& result);
  [[nodiscard]] bool DecodeHeaderBlock(std::string_view block,
                                       DecodeResult& result) {
    return DecodeHeaderBlock(reinterpret_cast<const uint8_t*>(block.data()),
                             block.size(), result);
  }

 private:
  bool DecodeIntegerField(uint8_t prefixBits, uint64_t& out) noexcept;
  bool DecodeString(std::string& out);
  bool HandleIndexed(DecodeResult& result);
  bool HandleLiteralWithIncremental(DecodeResult& result);
  bool HandleLiteralWithoutIndexing(DecodeResult& result);
  bool HandleLiteralNeverIndexed(DecodeResult& result);
  bool HandleDynamicTableSizeUpdate(DecodeResult& result);
  bool HandleLiteralInternal(uint8_t prefixBits, std::string& name,
                             std::string& value);
  bool EmitHeader(std::string_view name, std::string_view value,
                  DecodeResult& result);

  DynamicTable mTable;
  uint32_t mMaxAllowedTableSize{kDefaultTableSize};
  const uint8_t* mData{nullptr};
  size_t mSize{0};
  size_t mOffset{0};
  uint32_t mMaxHeaderListSize{0};
  uint32_t mHeaderListSize{0};
  bool mListSizeExceeded{false};
  bool mSeenRegularHeader{false};
  bool mTableUpdateAllowed{true};
  uint8_t mTableUpdateCount{0};
  uint8_t mSeenPseudoHeaders{0};
  bool mStreamError{false};
  bool mCompressionError{false};
};

}  // namespace network::http::hpack
