/* MPL 2.0 - network/quic (QPACK RFC 9204)
 *
 * Перевод на C++20 Rust-крейта Mozilla neqo-qpack:
 *   - third_party/rust/neqo-qpack/src/static_table.rs (все 99 записей RFC 9204)
 *   - third_party/rust/neqo-qpack/src/table.rs        (динамическая таблица)
 *   - third_party/rust/neqo-qpack/src/encoder.rs      (кодировщик полей и инструкций)
 *   - third_party/rust/neqo-qpack/src/decoder.rs      (декодер полей и инструкций)
 */
#pragma once

#include <array>
#include <cstdint>
#include <deque>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace network::quic::qpack {

inline constexpr size_t kStaticTableSize = 99;
inline constexpr uint64_t kEntryOverhead = 32;

struct HeaderField {
  std::string name;
  std::string value;
  bool operator==(const HeaderField& o) const = default;
};

struct StaticEntry {
  std::string_view name;
  std::string_view value;
};

// Полная 99-элементная статическая таблица RFC 9204 Приложение A.
const std::array<StaticEntry, kStaticTableSize>& StaticTable() noexcept;

// Динамическая таблица QPACK с абсолютной индексацией (insertCount / droppedCount).
class DynamicTable {
 public:
  explicit DynamicTable(uint64_t capacity = 0) noexcept;

  bool SetCapacity(uint64_t newCapacity) noexcept;
  uint64_t Capacity() const noexcept { return mCapacity; }
  uint64_t UsedBytes() const noexcept { return mUsedBytes; }
  uint64_t InsertCount() const noexcept { return mInsertCount; }
  uint64_t DroppedCount() const noexcept { return mDroppedCount; }
  size_t Count() const noexcept { return mEntries.size(); }

  // Вставка новой записи (возвращает абсолютный индекс, либо nullopt если > capacity).
  std::optional<uint64_t> Insert(std::string_view name, std::string_view value);

  // Дублирование записи по относительному индексу от InsertCount (RFC 9204 §4.3.4).
  std::optional<uint64_t> Duplicate(uint64_t relativeIndex);

  // Доступ по абсолютному индексу [DroppedCount, InsertCount).
  const HeaderField* GetAbsolute(uint64_t absoluteIndex) const noexcept;

  // Доступ по относительному индексу относительно заданного base (base - 1 - rel).
  const HeaderField* GetRelative(uint64_t base, uint64_t relativeIndex) const noexcept;

  // Доступ по post-base индексу (base + postBaseIndex).
  const HeaderField* GetPostBase(uint64_t base, uint64_t postBaseIndex) const noexcept;

  // Поиск точного совпадения или совпадения имени в динамической таблице.
  std::optional<uint64_t> FindExact(std::string_view name,
                                    std::string_view value) const noexcept;
  std::optional<uint64_t> FindName(std::string_view name) const noexcept;

 private:
  void EvictTo(uint64_t targetBytes) noexcept;

  uint64_t mCapacity{0};
  uint64_t mUsedBytes{0};
  uint64_t mInsertCount{0};
  uint64_t mDroppedCount{0};
  std::deque<HeaderField> mEntries;  // front() = старейшая (индекс mDroppedCount)
};

// Кодировщик QPACK (генерирует поток инструкций кодировщика и блоки заголовков).
class QpackEncoder {
 public:
  explicit QpackEncoder(uint64_t maxTableCapacity = 4096,
                        bool useHuffman = true);

  // Изменение ёмкости динамической таблицы (эмитит Set Dynamic Table Capacity).
  void SetCapacity(uint64_t newCapacity, std::vector<uint8_t>& encoderStreamOut);

  // Кодирование блока заголовков в формат Field Section RFC 9204 §4.5.
  // Новые записи вставляются в динамическую таблицу с записью инструкций в encoderStreamOut.
  bool EncodeHeaderBlock(const std::vector<HeaderField>& headers,
                         std::vector<uint8_t>& fieldSectionOut,
                         std::vector<uint8_t>& encoderStreamOut);

  const DynamicTable& Table() const noexcept { return mTable; }

 private:
  uint64_t mMaxCapacity;
  bool mUseHuffman;
  DynamicTable mTable;
};

// Декодер QPACK (обрабатывает поток инструкций кодировщика и декодирует Field Section).
class QpackDecoder {
 public:
  explicit QpackDecoder(uint64_t maxTableCapacity = 4096);

  // Применение потока инструкций кодировщика (RFC 9204 §4.3).
  bool FeedEncoderStream(std::span<const uint8_t> instructions);

  // Декодирование Field Section (RFC 9204 §4.5).
  bool DecodeHeaderBlock(std::span<const uint8_t> fieldSection,
                         std::vector<HeaderField>& outHeaders) const;

  const DynamicTable& Table() const noexcept { return mTable; }

 private:
  uint64_t mMaxCapacity;
  DynamicTable mTable;
};

}  // namespace network::quic::qpack
