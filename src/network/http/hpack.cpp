/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

// Трансляция netwerk/protocol/http/Http2Compression.{h,cpp} на C++20
// (полная реализация RFC 7541 HPACK).

#include "network/http/hpack.hpp"

#include <algorithm>
#include <cstring>
#include <mutex>

#include "network/http/http_head.hpp"

namespace network::http::hpack {

namespace {

// RFC 7541 Приложение B: коды Хаффмана для символов 0..256 (256 = EOS).
struct HuffmanCode {
  uint32_t code;
  uint8_t bits;
};

// Точная таблица из RFC 7541 Appendix B / Http2HuffmanOutgoing.h.
constexpr HuffmanCode kHuffmanOutgoing[257] = {
    {0x00001ff8, 13}, {0x007fffd8, 23}, {0x0fffffe2, 28}, {0x0fffffe3, 28},
    {0x0fffffe4, 28}, {0x0fffffe5, 28}, {0x0fffffe6, 28}, {0x0fffffe7, 28},
    {0x0fffffe8, 28}, {0x00ffffea, 24}, {0x3ffffffc, 30}, {0x0fffffe9, 28},
    {0x0fffffea, 28}, {0x3ffffffd, 30}, {0x0fffffeb, 28}, {0x0fffffec, 28},
    {0x0fffffed, 28}, {0x0fffffee, 28}, {0x0fffffef, 28}, {0x0ffffff0, 28},
    {0x0ffffff1, 28}, {0x0ffffff2, 28}, {0x3ffffffe, 30}, {0x0ffffff3, 28},
    {0x0ffffff4, 28}, {0x0ffffff5, 28}, {0x0ffffff6, 28}, {0x0ffffff7, 28},
    {0x0ffffff8, 28}, {0x0ffffff9, 28}, {0x0ffffffa, 28}, {0x0ffffffb, 28},
    {0x00000014, 6},  {0x000003f8, 10}, {0x000003f9, 10}, {0x00000ffa, 12},
    {0x00001ff9, 13}, {0x00000015, 6},  {0x000000f8, 8},  {0x000007fa, 11},
    {0x000003fa, 10}, {0x000003fb, 10}, {0x000000f9, 8},  {0x000007fb, 11},
    {0x000000fa, 8},  {0x00000016, 6},  {0x00000017, 6},  {0x00000018, 6},
    {0x00000000, 5},  {0x00000001, 5},  {0x00000002, 5},  {0x00000019, 6},
    {0x0000001a, 6},  {0x0000001b, 6},  {0x0000001c, 6},  {0x0000001d, 6},
    {0x0000001e, 6},  {0x0000001f, 6},  {0x0000005c, 7},  {0x000000fb, 8},
    {0x00007ffc, 15}, {0x00000020, 6},  {0x00000ffb, 12}, {0x000003fc, 10},
    {0x00001ffa, 13}, {0x00000021, 6},  {0x0000005d, 7},  {0x0000005e, 7},
    {0x0000005f, 7},  {0x00000060, 7},  {0x00000061, 7},  {0x00000062, 7},
    {0x00000063, 7},  {0x00000064, 7},  {0x00000065, 7},  {0x00000066, 7},
    {0x00000067, 7},  {0x00000068, 7},  {0x00000069, 7},  {0x0000006a, 7},
    {0x0000006b, 7},  {0x0000006c, 7},  {0x0000006d, 7},  {0x0000006e, 7},
    {0x0000006f, 7},  {0x00000070, 7},  {0x00000071, 7},  {0x00000072, 7},
    {0x000000fc, 8},  {0x00000073, 7},  {0x000000fd, 8},  {0x00001ffb, 13},
    {0x0007fff0, 19}, {0x00001ffc, 13}, {0x00003ffc, 14}, {0x00000022, 6},
    {0x00007ffd, 15}, {0x00000003, 5},  {0x00000023, 6},  {0x00000004, 5},
    {0x00000024, 6},  {0x00000005, 5},  {0x00000025, 6},  {0x00000026, 6},
    {0x00000027, 6},  {0x00000006, 5},  {0x00000074, 7},  {0x00000075, 7},
    {0x00000028, 6},  {0x00000029, 6},  {0x0000002a, 6},  {0x00000007, 5},
    {0x0000002b, 6},  {0x00000076, 7},  {0x0000002c, 6},  {0x00000008, 5},
    {0x00000009, 5},  {0x0000002d, 6},  {0x00000077, 7},  {0x00000078, 7},
    {0x00000079, 7},  {0x0000007a, 7},  {0x0000007b, 7},  {0x00007ffe, 15},
    {0x000007fc, 11}, {0x00003ffd, 14}, {0x00001ffd, 13}, {0x0ffffffc, 28},
    {0x000fffe6, 20}, {0x003fffd2, 22}, {0x000fffe7, 20}, {0x000fffe8, 20},
    {0x003fffd3, 22}, {0x003fffd4, 22}, {0x003fffd5, 22}, {0x007fffd9, 23},
    {0x003fffd6, 22}, {0x007fffda, 23}, {0x007fffdb, 23}, {0x007fffdc, 23},
    {0x007fffdd, 23}, {0x007fffde, 23}, {0x00ffffeb, 24}, {0x007fffdf, 23},
    {0x00ffffec, 24}, {0x00ffffed, 24}, {0x003fffd7, 22}, {0x007fffe0, 23},
    {0x00ffffee, 24}, {0x007fffe1, 23}, {0x007fffe2, 23}, {0x007fffe3, 23},
    {0x007fffe4, 23}, {0x001fffdc, 21}, {0x003fffd8, 22}, {0x007fffe5, 23},
    {0x003fffd9, 22}, {0x007fffe6, 23}, {0x007fffe7, 23}, {0x00ffffef, 24},
    {0x003fffda, 22}, {0x001fffdd, 21}, {0x000fffe9, 20}, {0x003fffdb, 22},
    {0x003fffdc, 22}, {0x007fffe8, 23}, {0x007fffe9, 23}, {0x001fffde, 21},
    {0x007fffea, 23}, {0x003fffdd, 22}, {0x003fffde, 22}, {0x00fffff0, 24},
    {0x001fffdf, 21}, {0x003fffdf, 22}, {0x007fffeb, 23}, {0x007fffec, 23},
    {0x001fffe0, 21}, {0x001fffe1, 21}, {0x003fffe0, 22}, {0x001fffe2, 21},
    {0x007fffed, 23}, {0x003fffe1, 22}, {0x007fffee, 23}, {0x007fffef, 23},
    {0x000fffea, 20}, {0x003fffe2, 22}, {0x003fffe3, 22}, {0x003fffe4, 22},
    {0x007ffff0, 23}, {0x003fffe5, 22}, {0x003fffe6, 22}, {0x007ffff1, 23},
    {0x03ffffe0, 26}, {0x03ffffe1, 26}, {0x000fffeb, 20}, {0x0007fff1, 19},
    {0x003fffe7, 22}, {0x007ffff2, 23}, {0x003fffe8, 22}, {0x01ffffec, 25},
    {0x03ffffe2, 26}, {0x03ffffe3, 26}, {0x03ffffe4, 26}, {0x07ffffde, 27},
    {0x07ffffdf, 27}, {0x03ffffe5, 26}, {0x00fffff1, 24}, {0x01ffffed, 25},
    {0x0007fff2, 19}, {0x001fffe3, 21}, {0x03ffffe6, 26}, {0x07ffffe0, 27},
    {0x07ffffe1, 27}, {0x03ffffe7, 26}, {0x07ffffe2, 27}, {0x00fffff2, 24},
    {0x001fffe4, 21}, {0x001fffe5, 21}, {0x03ffffe8, 26}, {0x03ffffe9, 26},
    {0x0ffffffd, 28}, {0x07ffffe3, 27}, {0x07ffffe4, 27}, {0x07ffffe5, 27},
    {0x000fffec, 20}, {0x00fffff3, 24}, {0x000fffed, 20}, {0x001fffe6, 21},
    {0x003fffe9, 22}, {0x001fffe7, 21}, {0x001fffe8, 21}, {0x007ffff3, 23},
    {0x003fffea, 22}, {0x003fffeb, 22}, {0x01ffffee, 25}, {0x01ffffef, 25},
    {0x00fffff4, 24}, {0x00fffff5, 24}, {0x03ffffea, 26}, {0x007ffff4, 23},
    {0x03ffffeb, 26}, {0x07ffffe6, 27}, {0x03ffffec, 26}, {0x03ffffed, 26},
    {0x07ffffe7, 27}, {0x07ffffe8, 27}, {0x07ffffe9, 27}, {0x07ffffea, 27},
    {0x07ffffeb, 27}, {0x0ffffffe, 28}, {0x07ffffec, 27}, {0x07ffffed, 27},
    {0x07ffffee, 27}, {0x07ffffef, 27}, {0x07fffff0, 27}, {0x03ffffee, 26},
    {0x3fffffff, 30}};

// Узел двоичного дерева декодирования Хаффмана.
// Полное дерево для 257 листьев содержит ровно 513 узлов.
struct HuffmanNode {
  int16_t child[2];
  int16_t symbol;  // -1 для внутреннего узла, 0..256 для листа
};

struct HuffmanDecoderTrie {
  std::array<HuffmanNode, 520> nodes{};
  int nodeCount{1};
  bool initialized{false};
};

HuffmanDecoderTrie gHuffmanTrie;
std::once_flag gHuffmanOnce;

void EnsureHuffmanTrie() {
  std::call_once(gHuffmanOnce, []() {
    gHuffmanTrie.nodes[0] = {{-1, -1}, -1};
    gHuffmanTrie.nodeCount = 1;
    for (int sym = 0; sym < 257; ++sym) {
      uint32_t code = kHuffmanOutgoing[sym].code;
      uint8_t bits = kHuffmanOutgoing[sym].bits;
      int cur = 0;
      for (int i = static_cast<int>(bits) - 1; i >= 0; --i) {
        int b = static_cast<int>((code >> i) & 1U);
        int next = gHuffmanTrie.nodes[cur].child[b];
        if (next < 0) {
          next = gHuffmanTrie.nodeCount++;
          gHuffmanTrie.nodes[next] = {{-1, -1}, -1};
          gHuffmanTrie.nodes[cur].child[b] = static_cast<int16_t>(next);
        }
        cur = next;
      }
      gHuffmanTrie.nodes[cur].symbol = static_cast<int16_t>(sym);
    }
    gHuffmanTrie.initialized = true;
  });
}

bool IsConnectionSpecificHeader(std::string_view lowerName) noexcept {
  return lowerName == "connection" || lowerName == "host" ||
         lowerName == "keep-alive" || lowerName == "proxy-connection" ||
         lowerName == "transfer-encoding" || lowerName == "upgrade" ||
         lowerName == "sec-websocket-key";
}

// Проверка на наличие соединение-зависимой аутентификации (NTLM/Negotiate) в
// заголовке WWW-Authenticate / Proxy-Authenticate, как в Http2Compression.cpp.
bool HasConnectionBasedAuth(std::string_view headerValue) noexcept {
  size_t pos = 0;
  const size_t n = headerValue.size();
  while (pos < n) {
    size_t nl = headerValue.find('\n', pos);
    std::string_view line = (nl == std::string_view::npos)
                                ? headerValue.substr(pos)
                                : headerValue.substr(pos, nl - pos);
    line = TrimHttpWhitespace(line);
    if (EqualsIgnoreCase(line, "ntlm") || EqualsIgnoreCase(line, "negotiate")) {
      return true;
    }
    if (nl == std::string_view::npos) {
      break;
    }
    pos = nl + 1;
  }
  return false;
}

}  // namespace

//-----------------------------------------------------------------------------
// Статическая таблица RFC 7541 Приложение A (61 запись)
//-----------------------------------------------------------------------------

const std::array<std::pair<std::string_view, std::string_view>,
                 kStaticTableSize>&
StaticTable() noexcept {
  static constexpr std::array<std::pair<std::string_view, std::string_view>,
                              kStaticTableSize>
      kTable = {{
          {":authority", ""},
          {":method", "GET"},
          {":method", "POST"},
          {":path", "/"},
          {":path", "/index.html"},
          {":scheme", "http"},
          {":scheme", "https"},
          {":status", "200"},
          {":status", "204"},
          {":status", "206"},
          {":status", "304"},
          {":status", "400"},
          {":status", "404"},
          {":status", "500"},
          {"accept-charset", ""},
          {"accept-encoding", "gzip, deflate"},
          {"accept-language", ""},
          {"accept-ranges", ""},
          {"accept", ""},
          {"access-control-allow-origin", ""},
          {"age", ""},
          {"allow", ""},
          {"authorization", ""},
          {"cache-control", ""},
          {"content-disposition", ""},
          {"content-encoding", ""},
          {"content-language", ""},
          {"content-length", ""},
          {"content-location", ""},
          {"content-range", ""},
          {"content-type", ""},
          {"cookie", ""},
          {"date", ""},
          {"etag", ""},
          {"expect", ""},
          {"expires", ""},
          {"from", ""},
          {"host", ""},
          {"if-match", ""},
          {"if-modified-since", ""},
          {"if-none-match", ""},
          {"if-range", ""},
          {"if-unmodified-since", ""},
          {"last-modified", ""},
          {"link", ""},
          {"location", ""},
          {"max-forwards", ""},
          {"proxy-authenticate", ""},
          {"proxy-authorization", ""},
          {"range", ""},
          {"referer", ""},
          {"refresh", ""},
          {"retry-after", ""},
          {"server", ""},
          {"set-cookie", ""},
          {"strict-transport-security", ""},
          {"transfer-encoding", ""},
          {"user-agent", ""},
          {"vary", ""},
          {"via", ""},
          {"www-authenticate", ""},
      }};
  return kTable;
}

uint32_t EntrySize(std::string_view name, std::string_view value) noexcept {
  return static_cast<uint32_t>(name.size() + value.size() + kEntryOverhead);
}

//-----------------------------------------------------------------------------
// Префиксные целые числа RFC 7541 §5.1
//-----------------------------------------------------------------------------

void EncodeInteger(uint8_t prefixBits, uint64_t value, std::string& out) {
  uint64_t maxPrefix = (1ULL << prefixBits) - 1ULL;
  if (value < maxPrefix) {
    out.push_back(static_cast<char>(value));
    return;
  }
  out.push_back(static_cast<char>(maxPrefix));
  value -= maxPrefix;
  while (value >= 128ULL) {
    out.push_back(static_cast<char>((value & 0x7fULL) | 0x80ULL));
    value >>= 7;
  }
  out.push_back(static_cast<char>(value));
}

bool DecodeInteger(const uint8_t* data, size_t size, size_t& offset,
                   uint8_t prefixBits, uint64_t& out) noexcept {
  if (offset >= size || prefixBits == 0 || prefixBits > 8) {
    return false;
  }
  uint64_t mask = (1ULL << prefixBits) - 1ULL;
  uint64_t value = static_cast<uint64_t>(data[offset]) & mask;
  ++offset;
  if (value < mask) {
    out = value;
    return true;
  }
  uint32_t shift = 0;
  while (offset < size) {
    uint8_t b = data[offset++];
    if (shift >= 63 || value > 0x1fffffffULL) {
      return false;
    }
    uint64_t chunk = static_cast<uint64_t>(b & 0x7fU);
    value += chunk << shift;
    if (value > 0xffffffffULL) {
      return false;
    }
    if ((b & 0x80U) == 0) {
      out = value;
      return true;
    }
    shift += 7;
  }
  return false;
}

//-----------------------------------------------------------------------------
// Кодек Хаффмана RFC 7541 §5.2 и Приложение B
//-----------------------------------------------------------------------------

size_t HuffmanEncodedLength(std::string_view input) noexcept {
  uint64_t bitCount = 0;
  for (unsigned char c : input) {
    bitCount += kHuffmanOutgoing[c].bits;
  }
  return static_cast<size_t>((bitCount + 7) / 8);
}

std::string HuffmanEncode(std::string_view input) {
  std::string out;
  out.reserve(HuffmanEncodedLength(input));
  uint64_t accumulator = 0;
  uint8_t bitsUsed = 0;

  for (unsigned char c : input) {
    uint32_t code = kHuffmanOutgoing[c].code;
    uint8_t len = kHuffmanOutgoing[c].bits;
    accumulator = (accumulator << len) | code;
    bitsUsed = static_cast<uint8_t>(bitsUsed + len);
    while (bitsUsed >= 8) {
      bitsUsed = static_cast<uint8_t>(bitsUsed - 8);
      out.push_back(static_cast<char>((accumulator >> bitsUsed) & 0xffU));
    }
    // Маскируем оставшиеся биты, чтобы accumulator не переполнился.
    if (bitsUsed > 0) {
      accumulator &= (1ULL << bitsUsed) - 1ULL;
    } else {
      accumulator = 0;
    }
  }

  if (bitsUsed > 0) {
    // Дополняем оставшиеся биты единицами (префикс кода EOS).
    uint8_t pad = static_cast<uint8_t>(8 - bitsUsed);
    uint8_t last = static_cast<uint8_t>(
        ((accumulator << pad) | ((1U << pad) - 1U)) & 0xffU);
    out.push_back(static_cast<char>(last));
  }
  return out;
}

bool HuffmanDecode(const uint8_t* data, size_t size, std::string& out) {
  EnsureHuffmanTrie();
  out.clear();
  if (size == 0) {
    return true;
  }
  // Приблизительная резервировка (в среднем > 1 символ на байт).
  out.reserve(size * 2);

  int cur = 0;
  int pendingBits = 0;
  bool allPendingOnes = true;

  for (size_t i = 0; i < size; ++i) {
    uint8_t byte = data[i];
    for (int bitIdx = 7; bitIdx >= 0; --bitIdx) {
      int b = static_cast<int>((byte >> bitIdx) & 1U);
      ++pendingBits;
      if (b == 0) {
        allPendingOnes = false;
      }
      int next = gHuffmanTrie.nodes[cur].child[b];
      if (next < 0) {
        out.clear();
        return false;
      }
      cur = next;
      int sym = gHuffmanTrie.nodes[cur].symbol;
      if (sym >= 0) {
        if (sym == 256) {
          // Символ EOS недопустим внутри закодированной строки (RFC 7541 §5.2).
          out.clear();
          return false;
        }
        out.push_back(static_cast<char>(sym));
        cur = 0;
        pendingBits = 0;
        allPendingOnes = true;
      }
    }
  }

  // Валидация паддинга: не более 7 бит и только единичные биты (префикс EOS).
  if (pendingBits > 7) {
    out.clear();
    return false;
  }
  if (pendingBits > 0 && !allPendingOnes) {
    out.clear();
    return false;
  }
  return true;
}

bool HuffmanDecode(std::string_view input, std::string& out) {
  return HuffmanDecode(reinterpret_cast<const uint8_t*>(input.data()),
                       input.size(), out);
}

//-----------------------------------------------------------------------------
// DynamicTable
//-----------------------------------------------------------------------------

DynamicTable::DynamicTable(uint32_t maxSize) noexcept : mMaxSize(maxSize) {}

void DynamicTable::SetMaxSize(uint32_t maxSize) noexcept {
  mMaxSize = maxSize;
  // Вытесняем записи с конца (наиболее старые) до соблюдения нового размера.
  while (mCurrentSize > mMaxSize && !mEntries.empty()) {
    mCurrentSize -= mEntries.back().Size();
    mEntries.pop_back();
  }
}

bool DynamicTable::Add(std::string_view name, std::string_view value) {
  uint32_t entrySize = EntrySize(name, value);
  if (entrySize > mMaxSize) {
    // RFC 7541 §4.4: запись больше максимального размера таблицы не добавляется,
    // а таблица освобождается целиком.
    Clear();
    return false;
  }
  while (mCurrentSize + entrySize > mMaxSize && !mEntries.empty()) {
    mCurrentSize -= mEntries.back().Size();
    mEntries.pop_back();
  }
  mEntries.push_front(HeaderEntry{std::string(name), std::string(value)});
  mCurrentSize += entrySize;
  return true;
}

void DynamicTable::Clear() noexcept {
  mCurrentSize = 0;
  mEntries.clear();
}

bool DynamicTable::GetEntry(uint64_t index1Based, std::string_view& name,
                            std::string_view& value) const noexcept {
  if (index1Based == 0) {
    return false;
  }
  if (index1Based <= kStaticTableSize) {
    const auto& entry = StaticTable()[index1Based - 1];
    name = entry.first;
    value = entry.second;
    return true;
  }
  uint64_t dynIdx = index1Based - (kStaticTableSize + 1);
  if (dynIdx >= mEntries.size()) {
    return false;
  }
  const HeaderEntry& e = mEntries[static_cast<size_t>(dynIdx)];
  name = e.name;
  value = e.value;
  return true;
}

//-----------------------------------------------------------------------------
// HpackEncoder
//-----------------------------------------------------------------------------

HpackEncoder::HpackEncoder(uint32_t maxTableSize)
    : mTable(maxTableSize), mMaxAllowedTableSize(maxTableSize) {}

void HpackEncoder::SetMaxTableSize(uint32_t maxTableSize) noexcept {
  mMaxAllowedTableSize = maxTableSize;
  mTable.SetMaxSize(maxTableSize);
  if (!mPendingTableUpdate) {
    mPendingTableUpdate = true;
    mLowestPendingSize = maxTableSize;
  } else if (maxTableSize < mLowestPendingSize) {
    mLowestPendingSize = maxTableSize;
  }
}

void HpackEncoder::SetAllowedTableSize(uint32_t maxAllowedSize) noexcept {
  mMaxAllowedTableSize = maxAllowedSize;
  if (mTable.MaxSize() > maxAllowedSize) {
    mTable.SetMaxSize(maxAllowedSize);
  }
}

void HpackEncoder::EncodeTableSizeUpdate(uint32_t newSize, std::string& out) {
  size_t offset = out.size();
  EncodeInteger(5, newSize, out);
  out[offset] = static_cast<char>(
      (static_cast<uint8_t>(out[offset]) & 0x1fU) | 0x20U);
}

void HpackEncoder::AppendString(std::string_view s, std::string& out) {
  if (mUseHuffman) {
    std::string encoded = HuffmanEncode(s);
    size_t offset = out.size();
    EncodeInteger(7, encoded.size(), out);
    out[offset] =
        static_cast<char>((static_cast<uint8_t>(out[offset]) & 0x7fU) | 0x80U);
    out.append(encoded);
  } else {
    EncodeInteger(7, s.size(), out);
    out.append(s);
  }
}

void HpackEncoder::DoOutput(OutputMode mode, std::string_view name,
                            std::string_view value, uint32_t index1Based,
                            std::string& out) {
  size_t offset = out.size();
  switch (mode) {
    case OutputMode::kNeverIndexedLiteral:
      EncodeInteger(4, index1Based, out);
      out[offset] = static_cast<char>(
          (static_cast<uint8_t>(out[offset]) & 0x0fU) | 0x10U);
      if (index1Based == 0) {
        AppendString(name, out);
      }
      AppendString(value, out);
      break;

    case OutputMode::kPlainLiteral:
      EncodeInteger(4, index1Based, out);
      out[offset] = static_cast<char>(static_cast<uint8_t>(out[offset]) & 0x0fU);
      if (index1Based == 0) {
        AppendString(name, out);
      }
      AppendString(value, out);
      break;

    case OutputMode::kIndexedLiteral:
      EncodeInteger(6, index1Based, out);
      out[offset] = static_cast<char>(
          (static_cast<uint8_t>(out[offset]) & 0x3fU) | 0x40U);
      if (index1Based == 0) {
        AppendString(name, out);
      }
      AppendString(value, out);
      break;

    case OutputMode::kIndex:
      EncodeInteger(7, index1Based, out);
      out[offset] = static_cast<char>(
          (static_cast<uint8_t>(out[offset]) & 0x7fU) | 0x80U);
      break;
  }
}

void HpackEncoder::ProcessHeader(std::string_view name, std::string_view value,
                                 bool noLocalIndex, bool neverIndex,
                                 std::string& out) {
  uint32_t newSize = EntrySize(name, value);
  uint32_t totalEntries =
      static_cast<uint32_t>(kStaticTableSize + mTable.Count());
  uint32_t matchedIndex1Based = 0;
  uint32_t nameRef1Based = 0;
  bool match = false;

  for (uint32_t idx = 0; idx < totalEntries; ++idx) {
    uint32_t idx1 = idx + 1;
    std::string_view entryName;
    std::string_view entryValue;
    if (!mTable.GetEntry(idx1, entryName, entryValue)) {
      continue;
    }
    if (entryName == name) {
      if (nameRef1Based == 0) {
        nameRef1Based = idx1;
      }
      if (entryValue == value) {
        match = true;
        matchedIndex1Based = idx1;
        break;
      }
    }
  }

  // Порт Http2Compressor::ProcessHeader с сохранением всех правил Gecko:
  if (!match || noLocalIndex || neverIndex) {
    if (neverIndex) {
      DoOutput(OutputMode::kNeverIndexedLiteral, name, value, nameRef1Based,
               out);
      return;
    }
    if (noLocalIndex || newSize > (mTable.MaxSize() / 2) ||
        mTable.MaxSize() < 128) {
      DoOutput(OutputMode::kPlainLiteral, name, value, nameRef1Based, out);
      return;
    }
    DoOutput(OutputMode::kIndexedLiteral, name, value, nameRef1Based, out);
    (void)mTable.Add(name, value);
    return;
  }

  DoOutput(OutputMode::kIndex, name, value, matchedIndex1Based, out);
}

void HpackEncoder::EncodeHeader(std::string_view name, std::string_view value,
                                std::string& out, bool noIndex,
                                bool neverIndex) {
  ProcessHeader(name, value, noIndex, neverIndex, out);
}

void HpackEncoder::EncodeHeaderBlock(
    const std::vector<std::pair<std::string_view, std::string_view>>& headers,
    std::string& out) {
  out.clear();
  mParsedContentLength = -1;

  if (mPendingTableUpdate) {
    if (mLowestPendingSize < mTable.MaxSize()) {
      EncodeTableSizeUpdate(mLowestPendingSize, out);
    }
    EncodeTableSizeUpdate(mTable.MaxSize(), out);
    mPendingTableUpdate = false;
  }

  for (const auto& [name, value] : headers) {
    bool neverIndex = (name == "authorization");
    ProcessHeader(name, value, false, neverIndex, out);
  }
}

void HpackEncoder::EncodeHttpRequestBlock(std::string_view flatHttpHeaders,
                                          std::string_view method,
                                          std::string_view path,
                                          std::string_view host,
                                          std::string_view scheme,
                                          std::string_view protocol,
                                          bool simpleConnectForm,
                                          std::string& out,
                                          bool addTEHeader) {
  out.clear();
  mParsedContentLength = -1;

  bool isWebsocket = (!simpleConnectForm && !protocol.empty());

  if (mPendingTableUpdate) {
    if (mLowestPendingSize < mTable.MaxSize()) {
      EncodeTableSizeUpdate(mLowestPendingSize, out);
    }
    EncodeTableSizeUpdate(mTable.MaxSize(), out);
    mPendingTableUpdate = false;
  }

  // Псевдо-заголовки идут первыми (RFC 9113 §8.3).
  if (!simpleConnectForm) {
    ProcessHeader(":method", method, false, false, out);
    ProcessHeader(":path", path, true, false, out);
    ProcessHeader(":authority", host, false, false, out);
    ProcessHeader(":scheme", scheme, false, false, out);
    if (isWebsocket) {
      ProcessHeader(":protocol", protocol, false, false, out);
    }
  } else {
    ProcessHeader(":method", method, false, false, out);
    ProcessHeader(":authority", host, false, false, out);
  }

  // Пропускаем строку запроса до первого CRLF.
  size_t pos = flatHttpHeaders.find("\r\n");
  if (pos != std::string_view::npos) {
    pos += 2;
    while (pos < flatHttpHeaders.size()) {
      size_t crlf = flatHttpHeaders.find("\r\n", pos);
      if (crlf == std::string_view::npos) {
        break;
      }
      if (crlf == pos) {
        break;
      }
      std::string_view line = flatHttpHeaders.substr(pos, crlf - pos);
      pos = crlf + 2;

      size_t colon = line.find(':');
      if (colon == std::string_view::npos) {
        continue;
      }
      std::string name = ToLowerAscii(line.substr(0, colon));
      std::string_view value = TrimHttpWhitespace(line.substr(colon + 1));

      if (IsConnectionSpecificHeader(name) || name == "te") {
        continue;
      }
      if (!name.empty() && name[0] == ':') {
        continue;
      }

      if (name == "content-length") {
        int64_t len = 0;
        // ParseInt64 для Content-Length.
        bool allDigits = !value.empty();
        uint64_t acc = 0;
        for (unsigned char c : value) {
          if (c < '0' || c > '9') {
            allDigits = false;
            break;
          }
          acc = acc * 10 + static_cast<uint64_t>(c - '0');
          if (acc > static_cast<uint64_t>(INT64_MAX)) {
            allDigits = false;
            break;
          }
        }
        if (allDigits) {
          len = static_cast<int64_t>(acc);
          mParsedContentLength = len;
        }
      }

      if (name == "cookie") {
        // Разбиение cookie по "; " на отдельные заголовки (как в Gecko).
        size_t cookieStart = 0;
        while (cookieStart <= value.size()) {
          size_t sep = value.find("; ", cookieStart);
          std::string_view piece = (sep == std::string_view::npos)
                                       ? value.substr(cookieStart)
                                       : value.substr(cookieStart, sep - cookieStart);
          ProcessHeader("cookie", piece, false, piece.size() < 20, out);
          if (sep == std::string_view::npos) {
            break;
          }
          cookieStart = sep + 2;
        }
      } else {
        bool neverIndex = (name == "authorization");
        ProcessHeader(name, value, false, neverIndex, out);
      }
    }
  }

  if (addTEHeader && !simpleConnectForm && !isWebsocket) {
    ProcessHeader("te", "trailers", false, false, out);
  }
}

//-----------------------------------------------------------------------------
// HpackDecoder
//-----------------------------------------------------------------------------

HpackDecoder::HpackDecoder(uint32_t maxTableSize,
                           uint32_t maxHeaderListSize)
    : mTable(maxTableSize),
      mMaxAllowedTableSize(maxTableSize),
      mMaxHeaderListSize(maxHeaderListSize) {}

void HpackDecoder::SetMaxAllowedTableSize(uint32_t maxAllowed) noexcept {
  mMaxAllowedTableSize = maxAllowed;
  if (mTable.MaxSize() > maxAllowed) {
    mTable.SetMaxSize(maxAllowed);
  }
}

bool HpackDecoder::DecodeIntegerField(uint8_t prefixBits, uint64_t& out) noexcept {
  if (!DecodeInteger(mData, mSize, mOffset, prefixBits, out)) {
    mCompressionError = true;
    return false;
  }
  return true;
}

bool HpackDecoder::DecodeString(std::string& out) {
  if (mOffset >= mSize) {
    mCompressionError = true;
    return false;
  }
  bool huffman = (mData[mOffset] & 0x80U) != 0;
  uint64_t strLen = 0;
  if (!DecodeIntegerField(7, strLen)) {
    return false;
  }
  if (strLen > mSize - mOffset) {
    mCompressionError = true;
    return false;
  }
  if (huffman) {
    if (!HuffmanDecode(mData + mOffset, static_cast<size_t>(strLen), out)) {
      mCompressionError = true;
      return false;
    }
  } else {
    out.assign(reinterpret_cast<const char*>(mData + mOffset),
               static_cast<size_t>(strLen));
  }
  mOffset += static_cast<size_t>(strLen);
  return true;
}

bool HpackDecoder::EmitHeader(std::string_view name, std::string_view value,
                              DecodeResult& result) {
  if (mMaxHeaderListSize > 0 && !mListSizeExceeded) {
    uint32_t sz = EntrySize(name, value);
    if (mHeaderListSize > mMaxHeaderListSize ||
        sz > mMaxHeaderListSize - mHeaderListSize) {
      mListSizeExceeded = true;
    } else {
      mHeaderListSize += sz;
    }
  }
  if (mListSizeExceeded) {
    // Продолжаем декодирование для синхронизации HPACK-таблицы, но не
    // добавляем заголовки в результат.
    return true;
  }

  // RFC 9113 §8.2.1: имена заголовков должны быть в нижнем регистре и являться
  // валидными токенами (кроме лидирующего ':' у псевдо-заголовков).
  bool isPseudo = (!name.empty() && name[0] == ':');
  std::string_view nameForToken = isPseudo ? name.substr(1) : name;
  if (!IsValidToken(nameForToken)) {
    mStreamError = true;
    return true;
  }
  for (unsigned char c : name) {
    if (c >= 'A' && c <= 'Z') {
      mStreamError = true;
      return true;
    }
  }
  if (!IsValidHeaderValue(value)) {
    mStreamError = true;
    return true;
  }

  if (isPseudo) {
    if (mSeenRegularHeader) {
      // Псевдо-заголовок после обычного запрещён (RFC 9113 §8.3).
      mStreamError = true;
      return true;
    }
    uint8_t bit = 0;
    std::string* target = nullptr;
    if (name == ":status") {
      bit = 1u << 0;
      target = &result.status;
    } else if (name == ":authority") {
      bit = 1u << 1;
      target = &result.host;
    } else if (name == ":scheme") {
      bit = 1u << 2;
      target = &result.scheme;
    } else if (name == ":path") {
      bit = 1u << 3;
      target = &result.path;
    } else if (name == ":method") {
      bit = 1u << 4;
      target = &result.method;
    } else if (name == ":protocol") {
      bit = 1u << 5;
      target = &result.protocol;
    } else {
      // Неизвестный псевдо-заголовок запрещён.
      mStreamError = true;
      return true;
    }
    if (mSeenPseudoHeaders & bit) {
      mStreamError = true;
      return true;
    }
    mSeenPseudoHeaders |= bit;
    target->assign(value);
    result.headers.push_back(DecodedHeader{std::string(name), std::string(value)});
    return true;
  }

  mSeenRegularHeader = true;

  std::string lowerName = ToLowerAscii(name);
  result.headers.push_back(DecodedHeader{lowerName, std::string(value)});

  if (lowerName == "www-authenticate" ||
      lowerName == "proxy-authenticate") {
    if (HasConnectionBasedAuth(value)) {
      // Сигнал о connection-based auth для отката на HTTP/1.1 (RFC 9113).
      result.connectionBasedAuth = true;
    }
  }
  return true;
}

bool HpackDecoder::HandleIndexed(DecodeResult& result) {
  uint64_t index = 0;
  if (!DecodeIntegerField(7, index)) {
    return false;
  }
  if (index == 0) {
    mCompressionError = true;
    return false;
  }
  std::string_view name;
  std::string_view value;
  if (!mTable.GetEntry(index, name, value)) {
    mCompressionError = true;
    return false;
  }
  return EmitHeader(name, value, result);
}

bool HpackDecoder::HandleLiteralInternal(uint8_t prefixBits, std::string& name,
                                         std::string& value) {
  uint64_t index = 0;
  if (!DecodeIntegerField(prefixBits, index)) {
    return false;
  }
  if (index == 0) {
    if (!DecodeString(name)) {
      return false;
    }
  } else {
    std::string_view refName;
    std::string_view refValue;
    if (!mTable.GetEntry(index, refName, refValue)) {
      mCompressionError = true;
      return false;
    }
    name.assign(refName);
  }
  if (!DecodeString(value)) {
    return false;
  }
  return true;
}

bool HpackDecoder::HandleLiteralWithIncremental(DecodeResult& result) {
  std::string name;
  std::string value;
  if (!HandleLiteralInternal(6, name, value)) {
    return false;
  }
  (void)EmitHeader(name, value, result);
  (void)mTable.Add(name, value);
  return true;
}

bool HpackDecoder::HandleLiteralWithoutIndexing(DecodeResult& result) {
  std::string name;
  std::string value;
  if (!HandleLiteralInternal(4, name, value)) {
    return false;
  }
  return EmitHeader(name, value, result);
}

bool HpackDecoder::HandleLiteralNeverIndexed(DecodeResult& result) {
  std::string name;
  std::string value;
  if (!HandleLiteralInternal(4, name, value)) {
    return false;
  }
  return EmitHeader(name, value, result);
}

bool HpackDecoder::HandleDynamicTableSizeUpdate(DecodeResult& result) {
  uint64_t newMaxSize = 0;
  if (!DecodeIntegerField(5, newMaxSize)) {
    return false;
  }
  // RFC 7541 §4.2: Dynamic Table Size Update разрешён только в начале блока
  // заголовков и не более двух раз (уменьшение + увеличение).
  if (!mTableUpdateAllowed || mTableUpdateCount >= 2) {
    mCompressionError = true;
    return false;
  }
  if (newMaxSize > mMaxAllowedTableSize) {
    // Получатель не может разрешить размер больше, чем его SETTINGS.
    mCompressionError = true;
    return false;
  }
  mTable.SetMaxSize(static_cast<uint32_t>(newMaxSize));
  ++mTableUpdateCount;
  (void)result;
  return true;
}

bool HpackDecoder::DecodeHeaderBlock(const uint8_t* data, size_t size,
                                     DecodeResult& result) {
  result = DecodeResult{};
  mData = data;
  mSize = size;
  mOffset = 0;
  mHeaderListSize = 0;
  mListSizeExceeded = false;
  mSeenRegularHeader = false;
  mTableUpdateAllowed = true;
  mTableUpdateCount = 0;
  mSeenPseudoHeaders = 0;
  mStreamError = false;
  mCompressionError = false;

  // Обновляем максимально допустимый размер таблицы из нашей настройки.
  // Примечание: вызывающая сторона управляет SetMaxAllowedTableSize().
  while (mOffset < mSize) {
    uint8_t b = data[mOffset];
    bool modifiesTable = false;
    if (b & 0x80U) {
      // Indexed Header Field (1xxxxxxx)
      mTableUpdateAllowed = false;
      if (!HandleIndexed(result)) {
        result.compressionError = mCompressionError;
        return false;
      }
    } else if (b & 0x40U) {
      // Literal Header Field with Incremental Indexing (01xxxxxx)
      mTableUpdateAllowed = false;
      modifiesTable = true;
      if (!HandleLiteralWithIncremental(result)) {
        result.compressionError = mCompressionError;
        return false;
      }
    } else if (b & 0x20U) {
      // Dynamic Table Size Update (001xxxxx)
      if (!HandleDynamicTableSizeUpdate(result)) {
        result.compressionError = mCompressionError;
        return false;
      }
    } else if (b & 0x10U) {
      // Literal Header Field Never Indexed (0001xxxx)
      mTableUpdateAllowed = false;
      if (!HandleLiteralNeverIndexed(result)) {
        result.compressionError = mCompressionError;
        return false;
      }
    } else {
      // Literal Header Field without Indexing (0000xxxx)
      mTableUpdateAllowed = false;
      if (!HandleLiteralWithoutIndexing(result)) {
        result.compressionError = mCompressionError;
        return false;
      }
    }
    if (mCompressionError) {
      result.compressionError = true;
      return false;
    }
    (void)modifiesTable;
  }

  if (mListSizeExceeded) {
    result.headerListSize = mHeaderListSize;
    result.streamError = true;
    return false;
  }
  result.headerListSize = mHeaderListSize;
  result.streamError = mStreamError;
  return !mCompressionError;
}

}  // namespace network::http::hpack
