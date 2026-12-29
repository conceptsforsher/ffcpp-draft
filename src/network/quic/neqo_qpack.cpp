/* MPL 2.0 - network/quic (QPACK RFC 9204)
 *
 * Реализация статической таблицы (99 записей из neqo-qpack/src/static_table.rs),
 * динамической таблицы и кодека QPACK Encoder/Decoder RFC 9204.
 */
#include "network/quic/neqo_qpack.hpp"

#include "network/http/hpack.hpp"

namespace network::quic::qpack {

namespace {

// Запись префиксного целого с заданным стартовым паттерном битов (RFC 7541 §5.1 / RFC 9204).
void WritePrefixedInt(uint8_t pattern, uint8_t prefixBits, uint64_t value,
                      std::vector<uint8_t>& out) {
  uint64_t maxPrefix = (1ULL << prefixBits) - 1ULL;
  if (value < maxPrefix) {
    out.push_back(static_cast<uint8_t>(pattern | static_cast<uint8_t>(value)));
    return;
  }
  out.push_back(static_cast<uint8_t>(pattern | static_cast<uint8_t>(maxPrefix)));
  value -= maxPrefix;
  while (value >= 128ULL) {
    out.push_back(static_cast<uint8_t>((value & 0x7FULL) | 0x80ULL));
    value >>= 7;
  }
  out.push_back(static_cast<uint8_t>(value));
}

bool ReadPrefixedInt(std::span<const uint8_t> data, size_t& offset,
                     uint8_t prefixBits, uint64_t& out) noexcept {
  if (offset >= data.size() || prefixBits == 0 || prefixBits > 8) {
    return false;
  }
  uint64_t mask = (1ULL << prefixBits) - 1ULL;
  uint64_t val = static_cast<uint64_t>(data[offset++]) & mask;
  if (val < mask) {
    out = val;
    return true;
  }
  uint32_t shift = 0;
  while (offset < data.size()) {
    uint8_t b = data[offset++];
    if (shift >= 56) return false;
    val += static_cast<uint64_t>(b & 0x7FU) << shift;
    if ((b & 0x80U) == 0) {
      out = val;
      return true;
    }
    shift += 7;
  }
  return false;
}

void WriteStringLiteral(uint8_t prefixPattern, uint8_t huffBitMask,
                        uint8_t lenPrefixBits, std::string_view s,
                        bool useHuffman, std::vector<uint8_t>& out) {
  if (useHuffman) {
    std::string huff = network::http::hpack::HuffmanEncode(s);
    if (huff.size() < s.size()) {
      WritePrefixedInt(static_cast<uint8_t>(prefixPattern | huffBitMask),
                       lenPrefixBits, huff.size(), out);
      out.insert(out.end(), huff.begin(), huff.end());
      return;
    }
  }
  WritePrefixedInt(prefixPattern, lenPrefixBits, s.size(), out);
  out.insert(out.end(), s.begin(), s.end());
}

bool ReadStringLiteral(std::span<const uint8_t> data, size_t& offset,
                       uint8_t huffBitMask, uint8_t lenPrefixBits,
                       std::string& out) {
  if (offset >= data.size()) return false;
  bool huffman = (data[offset] & huffBitMask) != 0;
  uint64_t len = 0;
  if (!ReadPrefixedInt(data, offset, lenPrefixBits, len) ||
      offset + len > data.size()) {
    return false;
  }
  if (huffman) {
    if (!network::http::hpack::HuffmanDecode(
            data.data() + offset, static_cast<size_t>(len), out)) {
      return false;
    }
  } else {
    out.assign(reinterpret_cast<const char*>(data.data() + offset),
               static_cast<size_t>(len));
  }
  offset += static_cast<size_t>(len);
  return true;
}

// Поиск в статической таблице (возвращает (exactIndex, nameIndex)).
std::pair<std::optional<size_t>, std::optional<size_t>> SearchStaticTable(
    std::string_view name, std::string_view value) noexcept {
  const auto& tbl = StaticTable();
  std::optional<size_t> nameMatch;
  for (size_t i = 0; i < tbl.size(); ++i) {
    if (tbl[i].name == name) {
      if (tbl[i].value == value) {
        return {i, i};
      }
      if (!nameMatch.has_value()) {
        nameMatch = i;
      }
    }
  }
  return {std::nullopt, nameMatch};
}

}  // namespace

//-----------------------------------------------------------------------------
// Статическая таблица QPACK RFC 9204 (точная копия neqo-qpack/src/static_table.rs)
//-----------------------------------------------------------------------------

const std::array<StaticEntry, kStaticTableSize>& StaticTable() noexcept {
  static constexpr std::array<StaticEntry, kStaticTableSize> kTable = {{
      {":authority", ""},                                                  // 0
      {":path", "/"},                                                      // 1
      {"age", "0"},                                                        // 2
      {"content-disposition", ""},                                         // 3
      {"content-length", "0"},                                             // 4
      {"cookie", ""},                                                      // 5
      {"date", ""},                                                        // 6
      {"etag", ""},                                                        // 7
      {"if-modified-since", ""},                                           // 8
      {"if-none-match", ""},                                               // 9
      {"last-modified", ""},                                               // 10
      {"link", ""},                                                        // 11
      {"location", ""},                                                    // 12
      {"referer", ""},                                                     // 13
      {"set-cookie", ""},                                                  // 14
      {":method", "CONNECT"},                                              // 15
      {":method", "DELETE"},                                               // 16
      {":method", "GET"},                                                  // 17
      {":method", "HEAD"},                                                 // 18
      {":method", "OPTIONS"},                                              // 19
      {":method", "POST"},                                                 // 20
      {":method", "PUT"},                                                  // 21
      {":scheme", "http"},                                                 // 22
      {":scheme", "https"},                                                // 23
      {":status", "103"},                                                  // 24
      {":status", "200"},                                                  // 25
      {":status", "304"},                                                  // 26
      {":status", "404"},                                                  // 27
      {":status", "503"},                                                  // 28
      {"accept", "*/*"},                                                   // 29
      {"accept", "application/dns-message"},                               // 30
      {"accept-encoding", "gzip, deflate, br"},                            // 31
      {"accept-ranges", "bytes"},                                          // 32
      {"access-control-allow-headers", "cache-control"},                   // 33
      {"access-control-allow-headers", "content-type"},                    // 34
      {"access-control-allow-origin", "*"},                                // 35
      {"cache-control", "max-age=0"},                                      // 36
      {"cache-control", "max-age=2592000"},                                // 37
      {"cache-control", "max-age=604800"},                                 // 38
      {"cache-control", "no-cache"},                                       // 39
      {"cache-control", "no-store"},                                       // 40
      {"cache-control", "public, max-age=31536000"},                       // 41
      {"content-encoding", "br"},                                          // 42
      {"content-encoding", "gzip"},                                        // 43
      {"content-type", "application/dns-message"},                         // 44
      {"content-type", "application/javascript"},                          // 45
      {"content-type", "application/json"},                                // 46
      {"content-type", "application/x-www-form-urlencoded"},               // 47
      {"content-type", "image/gif"},                                       // 48
      {"content-type", "image/jpeg"},                                      // 49
      {"content-type", "image/png"},                                       // 50
      {"content-type", "text/css"},                                        // 51
      {"content-type", "text/html; charset=utf-8"},                        // 52
      {"content-type", "text/plain"},                                      // 53
      {"content-type", "text/plain;charset=utf-8"},                        // 54
      {"range", "bytes=0-"},                                               // 55
      {"strict-transport-security", "max-age=31536000"},                   // 56
      {"strict-transport-security", "max-age=31536000; includesubdomains"},  // 57
      {"strict-transport-security", "max-age=31536000; includesubdomains; preload"},  // 58
      {"vary", "accept-encoding"},                                         // 59
      {"vary", "origin"},                                                  // 60
      {"x-content-type-options", "nosniff"},                               // 61
      {"x-xss-protection", "1; mode=block"},                               // 62
      {":status", "100"},                                                  // 63
      {":status", "204"},                                                  // 64
      {":status", "206"},                                                  // 65
      {":status", "302"},                                                  // 66
      {":status", "400"},                                                  // 67
      {":status", "403"},                                                  // 68
      {":status", "421"},                                                  // 69
      {":status", "425"},                                                  // 70
      {":status", "500"},                                                  // 71
      {"accept-language", ""},                                             // 72
      {"access-control-allow-credentials", "FALSE"},                       // 73
      {"access-control-allow-credentials", "TRUE"},                        // 74
      {"access-control-allow-headers", "*"},                               // 75
      {"access-control-allow-methods", "get"},                             // 76
      {"access-control-allow-methods", "get, post, options"},              // 77
      {"access-control-allow-methods", "options"},                         // 78
      {"access-control-expose-headers", "content-length"},                 // 79
      {"access-control-request-headers", "content-type"},                  // 80
      {"access-control-request-method", "get"},                            // 81
      {"access-control-request-method", "post"},                           // 82
      {"alt-svc", "clear"},                                                // 83
      {"authorization", ""},                                               // 84
      {"content-security-policy", "script-src 'none'; object-src 'none'; base-uri 'none'"},  // 85
      {"early-data", "1"},                                                 // 86
      {"expect-ct", ""},                                                   // 87
      {"forwarded", ""},                                                   // 88
      {"if-range", ""},                                                    // 89
      {"origin", ""},                                                      // 90
      {"purpose", "prefetch"},                                             // 91
      {"server", ""},                                                      // 92
      {"timing-allow-origin", "*"},                                        // 93
      {"upgrade-insecure-requests", "1"},                                  // 94
      {"user-agent", ""},                                                  // 95
      {"x-forwarded-for", ""},                                             // 96
      {"x-frame-options", "deny"},                                         // 97
      {"x-frame-options", "sameorigin"},                                   // 98
  }};
  return kTable;
}

//-----------------------------------------------------------------------------
// DynamicTable (RFC 9204 §3.2)
//-----------------------------------------------------------------------------

DynamicTable::DynamicTable(uint64_t capacity) noexcept : mCapacity(capacity) {}

bool DynamicTable::SetCapacity(uint64_t newCapacity) noexcept {
  mCapacity = newCapacity;
  EvictTo(mCapacity);
  return true;
}

void DynamicTable::EvictTo(uint64_t targetBytes) noexcept {
  while (mUsedBytes > targetBytes && !mEntries.empty()) {
    const auto& oldest = mEntries.front();
    mUsedBytes -= oldest.name.size() + oldest.value.size() + kEntryOverhead;
    mEntries.pop_front();
    ++mDroppedCount;
  }
}

std::optional<uint64_t> DynamicTable::Insert(std::string_view name,
                                             std::string_view value) {
  uint64_t entryBytes = name.size() + value.size() + kEntryOverhead;
  if (entryBytes > mCapacity) {
    return std::nullopt;
  }
  EvictTo(mCapacity - entryBytes);
  mEntries.push_back(HeaderField{std::string(name), std::string(value)});
  mUsedBytes += entryBytes;
  return mInsertCount++;
}

std::optional<uint64_t> DynamicTable::Duplicate(uint64_t relativeIndex) {
  const HeaderField* src = GetRelative(mInsertCount, relativeIndex);
  if (!src) return std::nullopt;
  std::string nameCopy = src->name;
  std::string valCopy = src->value;
  return Insert(nameCopy, valCopy);
}

const HeaderField* DynamicTable::GetAbsolute(
    uint64_t absoluteIndex) const noexcept {
  if (absoluteIndex < mDroppedCount || absoluteIndex >= mInsertCount) {
    return nullptr;
  }
  return &mEntries[static_cast<size_t>(absoluteIndex - mDroppedCount)];
}

const HeaderField* DynamicTable::GetRelative(
    uint64_t base, uint64_t relativeIndex) const noexcept {
  if (base == 0 || relativeIndex >= base) {
    return nullptr;
  }
  return GetAbsolute(base - 1 - relativeIndex);
}

const HeaderField* DynamicTable::GetPostBase(
    uint64_t base, uint64_t postBaseIndex) const noexcept {
  if (postBaseIndex > mInsertCount || base > mInsertCount - postBaseIndex) {
    return nullptr;
  }
  return GetAbsolute(base + postBaseIndex);
}

std::optional<uint64_t> DynamicTable::FindExact(
    std::string_view name, std::string_view value) const noexcept {
  // Ищем от новейших к старейшим (наименьший относительный индекс).
  for (size_t i = mEntries.size(); i > 0; --i) {
    const auto& e = mEntries[i - 1];
    if (e.name == name && e.value == value) {
      return mDroppedCount + (i - 1);
    }
  }
  return std::nullopt;
}

std::optional<uint64_t> DynamicTable::FindName(
    std::string_view name) const noexcept {
  for (size_t i = mEntries.size(); i > 0; --i) {
    if (mEntries[i - 1].name == name) {
      return mDroppedCount + (i - 1);
    }
  }
  return std::nullopt;
}

//-----------------------------------------------------------------------------
// QpackEncoder (RFC 9204 §4.3 & §4.5)
//-----------------------------------------------------------------------------

QpackEncoder::QpackEncoder(uint64_t maxTableCapacity, bool useHuffman)
    : mMaxCapacity(maxTableCapacity),
      mUseHuffman(useHuffman),
      mTable(0) {}

void QpackEncoder::SetCapacity(uint64_t newCapacity,
                               std::vector<uint8_t>& encoderStreamOut) {
  if (newCapacity > mMaxCapacity) {
    newCapacity = mMaxCapacity;
  }
  mTable.SetCapacity(newCapacity);
  // Set Dynamic Table Capacity: 001xxxxx (5-bit prefix).
  WritePrefixedInt(0x20U, 5, newCapacity, encoderStreamOut);
}

bool QpackEncoder::EncodeHeaderBlock(const std::vector<HeaderField>& headers,
                                     std::vector<uint8_t>& fieldSectionOut,
                                     std::vector<uint8_t>& encoderStreamOut) {
  // Кодируем строки во временный буфер после предварительной вставки новых записей.
  const uint64_t base = mTable.InsertCount();
  uint64_t requiredInsertCount = 0;

  std::vector<uint8_t> body;
  for (const auto& h : headers) {
    auto [staticExact, staticName] = SearchStaticTable(h.name, h.value);
    if (staticExact.has_value()) {
      // Indexed Field Line (static): 11xxxxxx (6-bit prefix).
      WritePrefixedInt(0xC0U, 6, *staticExact, body);
      continue;
    }

    // Проверяем динамическую таблицу на точное совпадение.
    if (auto dynExact = mTable.FindExact(h.name, h.value)) {
      if (*dynExact + 1 > requiredInsertCount) {
        requiredInsertCount = *dynExact + 1;
      }
      if (*dynExact < base) {
        // Indexed Field Line (dynamic relative): 10xxxxxx (6-bit prefix).
        WritePrefixedInt(0x80U, 6, base - 1 - *dynExact, body);
      } else {
        // Indexed Field Line With Post-Base Index: 0001xxxx (4-bit prefix).
        WritePrefixedInt(0x10U, 4, *dynExact - base, body);
      }
      continue;
    }

    // Пытаемся вставить запись в динамическую таблицу (если позволяет ёмкость).
    uint64_t entryBytes = h.name.size() + h.value.size() + kEntryOverhead;
    if (mTable.Capacity() > 0 && entryBytes <= mTable.Capacity()) {
      if (staticName.has_value()) {
        // Encoder instruction: Insert With Name Reference (static): 11xxxxxx.
        WritePrefixedInt(0xC0U, 6, *staticName, encoderStreamOut);
        WriteStringLiteral(0x00U, 0x80U, 7, h.value, mUseHuffman, encoderStreamOut);
      } else {
        // Encoder instruction: Insert With Literal Name: 01Hxxxxx (5-bit prefix).
        WriteStringLiteral(0x40U, 0x20U, 5, h.name, mUseHuffman, encoderStreamOut);
        WriteStringLiteral(0x00U, 0x80U, 7, h.value, mUseHuffman, encoderStreamOut);
      }
      if (auto absIdx = mTable.Insert(h.name, h.value)) {
        if (*absIdx + 1 > requiredInsertCount) {
          requiredInsertCount = *absIdx + 1;
        }
        // Используем Post-Base индекс, т.к. запись добавлена после base.
        WritePrefixedInt(0x10U, 4, *absIdx - base, body);
        continue;
      }
    }

    // Запасной вариант: Literal Field Line With Name Reference (static) или Literal Name.
    if (staticName.has_value()) {
      // 01NTxxxx (N=0, T=1 -> 0x50, 4-bit prefix).
      WritePrefixedInt(0x50U, 4, *staticName, body);
      WriteStringLiteral(0x00U, 0x80U, 7, h.value, mUseHuffman, body);
    } else {
      // 001NHxxx (N=0 -> 0x20, H=0x08, 3-bit name prefix).
      WriteStringLiteral(0x20U, 0x08U, 3, h.name, mUseHuffman, body);
      WriteStringLiteral(0x00U, 0x80U, 7, h.value, mUseHuffman, body);
    }
  }

  // Префикс Field Section (RFC 9204 §4.5.1): Encoded Required Insert Count + Delta Base.
  uint64_t encodedRic = 0;
  if (requiredInsertCount > 0) {
    uint64_t maxEntries = mMaxCapacity / kEntryOverhead;
    if (maxEntries == 0) return false;
    encodedRic = (requiredInsertCount % (2 * maxEntries)) + 1;
  }
  WritePrefixedInt(0x00U, 8, encodedRic, fieldSectionOut);

  if (base >= requiredInsertCount) {
    // Sign = 0, DeltaBase = Base - RequiredInsertCount.
    WritePrefixedInt(0x00U, 7, base - requiredInsertCount, fieldSectionOut);
  } else {
    // Sign = 1, DeltaBase = RequiredInsertCount - Base - 1.
    WritePrefixedInt(0x80U, 7, requiredInsertCount - base - 1, fieldSectionOut);
  }

  fieldSectionOut.insert(fieldSectionOut.end(), body.begin(), body.end());
  return true;
}

//-----------------------------------------------------------------------------
// QpackDecoder (RFC 9204 §4.3 & §4.5)
//-----------------------------------------------------------------------------

QpackDecoder::QpackDecoder(uint64_t maxTableCapacity)
    : mMaxCapacity(maxTableCapacity), mTable(0) {}

bool QpackDecoder::FeedEncoderStream(std::span<const uint8_t> instructions) {
  size_t offset = 0;
  while (offset < instructions.size()) {
    uint8_t first = instructions[offset];
    if ((first & 0x80U) != 0) {
      // Insert With Name Reference: 1Txxxxxx (6-bit prefix).
      bool isStatic = (first & 0x40U) != 0;
      uint64_t idx = 0;
      if (!ReadPrefixedInt(instructions, offset, 6, idx)) return false;
      std::string value;
      if (!ReadStringLiteral(instructions, offset, 0x80U, 7, value)) return false;

      std::string name;
      if (isStatic) {
        if (idx >= kStaticTableSize) return false;
        name.assign(StaticTable()[static_cast<size_t>(idx)].name);
      } else {
        const HeaderField* ref = mTable.GetRelative(mTable.InsertCount(), idx);
        if (!ref) return false;
        name = ref->name;
      }
      if (!mTable.Insert(name, value).has_value()) return false;
    } else if ((first & 0x40U) != 0) {
      // Insert With Literal Name: 01Hxxxxx (5-bit prefix).
      std::string name;
      std::string value;
      if (!ReadStringLiteral(instructions, offset, 0x20U, 5, name)) return false;
      if (!ReadStringLiteral(instructions, offset, 0x80U, 7, value)) return false;
      if (!mTable.Insert(name, value).has_value()) return false;
    } else if ((first & 0x20U) != 0) {
      // Set Dynamic Table Capacity: 001xxxxx (5-bit prefix).
      uint64_t cap = 0;
      if (!ReadPrefixedInt(instructions, offset, 5, cap)) return false;
      if (cap > mMaxCapacity) return false;
      mTable.SetCapacity(cap);
    } else {
      // Duplicate: 000xxxxx (5-bit prefix).
      uint64_t relIdx = 0;
      if (!ReadPrefixedInt(instructions, offset, 5, relIdx)) return false;
      if (!mTable.Duplicate(relIdx).has_value()) return false;
    }
  }
  return true;
}

bool QpackDecoder::DecodeHeaderBlock(std::span<const uint8_t> fieldSection,
                                     std::vector<HeaderField>& outHeaders) const {
  outHeaders.clear();
  size_t offset = 0;

  // 1. Декодирование Encoded Required Insert Count (RFC 9204 §4.5.1.1).
  uint64_t encodedRic = 0;
  if (!ReadPrefixedInt(fieldSection, offset, 8, encodedRic)) return false;

  uint64_t requiredInsertCount = 0;
  if (encodedRic != 0) {
    uint64_t maxEntries = mMaxCapacity / kEntryOverhead;
    if (maxEntries == 0) return false;
    uint64_t fullRange = 2 * maxEntries;
    if (encodedRic > fullRange) return false;

    uint64_t maxValue = mTable.InsertCount() + maxEntries;
    uint64_t maxWrapped = (maxValue / fullRange) * fullRange;
    requiredInsertCount = maxWrapped + encodedRic - 1;
    if (requiredInsertCount > maxValue) {
      if (requiredInsertCount <= fullRange) return false;
      requiredInsertCount -= fullRange;
    }
    if (requiredInsertCount == 0 || requiredInsertCount > mTable.InsertCount()) {
      return false;
    }
  }

  // 2. Декодирование Sign и Delta Base (RFC 9204 §4.5.1.2).
  if (offset >= fieldSection.size()) return false;
  bool sign = (fieldSection[offset] & 0x80U) != 0;
  uint64_t deltaBase = 0;
  if (!ReadPrefixedInt(fieldSection, offset, 7, deltaBase)) return false;

  uint64_t base = 0;
  if (!sign) {
    base = requiredInsertCount + deltaBase;
  } else {
    if (deltaBase + 1 > requiredInsertCount) return false;
    base = requiredInsertCount - deltaBase - 1;
  }

  // 3. Декодирование строк заголовков (RFC 9204 §4.5.2..4.5.6).
  while (offset < fieldSection.size()) {
    uint8_t b = fieldSection[offset];
    if ((b & 0x80U) != 0) {
      // Indexed Field Line: 1Txxxxxx (6-bit prefix).
      bool isStatic = (b & 0x40U) != 0;
      uint64_t idx = 0;
      if (!ReadPrefixedInt(fieldSection, offset, 6, idx)) return false;
      if (isStatic) {
        if (idx >= kStaticTableSize) return false;
        const auto& e = StaticTable()[static_cast<size_t>(idx)];
        outHeaders.push_back({std::string(e.name), std::string(e.value)});
      } else {
        const HeaderField* e = mTable.GetRelative(base, idx);
        if (!e) return false;
        outHeaders.push_back(*e);
      }
    } else if ((b & 0x40U) != 0) {
      // Literal Field Line With Name Reference: 01NTxxxx (4-bit prefix).
      bool isStatic = (b & 0x10U) != 0;
      uint64_t idx = 0;
      if (!ReadPrefixedInt(fieldSection, offset, 4, idx)) return false;
      std::string value;
      if (!ReadStringLiteral(fieldSection, offset, 0x80U, 7, value)) return false;
      if (isStatic) {
        if (idx >= kStaticTableSize) return false;
        outHeaders.push_back(
            {std::string(StaticTable()[static_cast<size_t>(idx)].name),
             std::move(value)});
      } else {
        const HeaderField* e = mTable.GetRelative(base, idx);
        if (!e) return false;
        outHeaders.push_back({e->name, std::move(value)});
      }
    } else if ((b & 0x20U) != 0) {
      // Literal Field Line With Literal Name: 001NHxxx (3-bit name prefix).
      std::string name;
      std::string value;
      if (!ReadStringLiteral(fieldSection, offset, 0x08U, 3, name)) return false;
      if (!ReadStringLiteral(fieldSection, offset, 0x80U, 7, value)) return false;
      outHeaders.push_back({std::move(name), std::move(value)});
    } else if ((b & 0x10U) != 0) {
      // Indexed Field Line With Post-Base Index: 0001xxxx (4-bit prefix).
      uint64_t idx = 0;
      if (!ReadPrefixedInt(fieldSection, offset, 4, idx)) return false;
      const HeaderField* e = mTable.GetPostBase(base, idx);
      if (!e) return false;
      outHeaders.push_back(*e);
    } else {
      // Literal Field Line With Post-Base Name Reference: 0000Nxxx (3-bit prefix).
      uint64_t idx = 0;
      if (!ReadPrefixedInt(fieldSection, offset, 3, idx)) return false;
      std::string value;
      if (!ReadStringLiteral(fieldSection, offset, 0x80U, 7, value)) return false;
      const HeaderField* e = mTable.GetPostBase(base, idx);
      if (!e) return false;
      outHeaders.push_back({e->name, std::move(value)});
    }
  }

  return true;
}

}  // namespace network::quic::qpack
