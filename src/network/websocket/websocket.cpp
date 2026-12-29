/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

// Трансляция netwerk/protocol/websocket/WebSocketChannel.cpp и
// WebSocketFrame.cpp (RFC 6455) на C++20.

#include "network/websocket/websocket.hpp"

#include <algorithm>
#include <cstring>

namespace network::websocket {

namespace {

inline uint32_t RotateLeft32(uint32_t v, unsigned bits) noexcept {
  return (v << bits) | (v >> (32U - bits));
}

uint16_t ReadUint16BE(const uint8_t* p) noexcept {
  return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8) |
                               static_cast<uint16_t>(p[1]));
}

uint64_t ReadUint64BE(const uint8_t* p) noexcept {
  return (static_cast<uint64_t>(p[0]) << 56) |
         (static_cast<uint64_t>(p[1]) << 48) |
         (static_cast<uint64_t>(p[2]) << 40) |
         (static_cast<uint64_t>(p[3]) << 32) |
         (static_cast<uint64_t>(p[4]) << 24) |
         (static_cast<uint64_t>(p[5]) << 16) |
         (static_cast<uint64_t>(p[6]) << 8) |
         static_cast<uint64_t>(p[7]);
}

uint32_t ReadUint32BE(const uint8_t* p) noexcept {
  return (static_cast<uint32_t>(p[0]) << 24) |
         (static_cast<uint32_t>(p[1]) << 16) |
         (static_cast<uint32_t>(p[2]) << 8) |
         static_cast<uint32_t>(p[3]);
}

void WriteUint16BE(uint8_t* p, uint16_t v) noexcept {
  p[0] = static_cast<uint8_t>((v >> 8) & 0xffU);
  p[1] = static_cast<uint8_t>(v & 0xffU);
}

void WriteUint32BE(uint8_t* p, uint32_t v) noexcept {
  p[0] = static_cast<uint8_t>((v >> 24) & 0xffU);
  p[1] = static_cast<uint8_t>((v >> 16) & 0xffU);
  p[2] = static_cast<uint8_t>((v >> 8) & 0xffU);
  p[3] = static_cast<uint8_t>(v & 0xffU);
}

void WriteUint64BE(uint8_t* p, uint64_t v) noexcept {
  p[0] = static_cast<uint8_t>((v >> 56) & 0xffU);
  p[1] = static_cast<uint8_t>((v >> 48) & 0xffU);
  p[2] = static_cast<uint8_t>((v >> 40) & 0xffU);
  p[3] = static_cast<uint8_t>((v >> 32) & 0xffU);
  p[4] = static_cast<uint8_t>((v >> 24) & 0xffU);
  p[5] = static_cast<uint8_t>((v >> 16) & 0xffU);
  p[6] = static_cast<uint8_t>((v >> 8) & 0xffU);
  p[7] = static_cast<uint8_t>(v & 0xffU);
}

uint32_t NextNonZeroMask() noexcept {
  // Простой детерминированный ненулевой генератор маски (xorshift32),
  // как требование Gecko "Never use a zero mask".
  static thread_local uint32_t state = 0x9e3779b9U;
  state ^= state << 13;
  state ^= state >> 17;
  state ^= state << 5;
  return state == 0 ? 0x12345678U : state;
}

}  // namespace

//-----------------------------------------------------------------------------
// Автономный SHA-1 (RFC 3174)
//-----------------------------------------------------------------------------

std::array<uint8_t, 20> Sha1(const uint8_t* data, size_t len) noexcept {
  uint32_t h0 = 0x67452301U;
  uint32_t h1 = 0xEFCDAB89U;
  uint32_t h2 = 0x98BADCFEU;
  uint32_t h3 = 0x10325476U;
  uint32_t h4 = 0xC3D2E1F0U;

  uint64_t bitLen = static_cast<uint64_t>(len) * 8ULL;

  // Создаём дополненное сообщение: данные + 0x80 + нули + 64-битная длина.
  size_t padLen = 64 - ((len + 9) % 64);
  if (padLen == 64) padLen = 0;
  std::vector<uint8_t> msg(len + 1 + padLen + 8, 0);
  if (len > 0 && data) {
    std::memcpy(msg.data(), data, len);
  }
  msg[len] = 0x80U;
  size_t totalLen = msg.size();
  for (int i = 0; i < 8; ++i) {
    msg[totalLen - 1 - static_cast<size_t>(i)] =
        static_cast<uint8_t>((bitLen >> (i * 8)) & 0xffU);
  }

  auto transform = [&](const uint8_t* block) {
    uint32_t w[80];
    for (int i = 0; i < 16; ++i) {
      w[i] = (static_cast<uint32_t>(block[i * 4]) << 24) |
             (static_cast<uint32_t>(block[i * 4 + 1]) << 16) |
             (static_cast<uint32_t>(block[i * 4 + 2]) << 8) |
             static_cast<uint32_t>(block[i * 4 + 3]);
    }
    for (int i = 16; i < 80; ++i) {
      w[i] = RotateLeft32(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
    }

    uint32_t a = h0, b = h1, c = h2, d = h3, e = h4;
    for (int i = 0; i < 80; ++i) {
      uint32_t f = 0;
      uint32_t k = 0;
      if (i < 20) {
        f = (b & c) | ((~b) & d);
        k = 0x5A827999U;
      } else if (i < 40) {
        f = b ^ c ^ d;
        k = 0x6ED9EBA1U;
      } else if (i < 60) {
        f = (b & c) | (b & d) | (c & d);
        k = 0x8F1BBCDCU;
      } else {
        f = b ^ c ^ d;
        k = 0xCA62C1D6U;
      }
      uint32_t temp = RotateLeft32(a, 5) + f + e + k + w[i];
      e = d;
      d = c;
      c = RotateLeft32(b, 30);
      b = a;
      a = temp;
    }

    h0 += a;
    h1 += b;
    h2 += c;
    h3 += d;
    h4 += e;
  };

  for (size_t offset = 0; offset < totalLen; offset += 64) {
    transform(msg.data() + offset);
  }

  std::array<uint8_t, 20> digest{};
  WriteUint32BE(digest.data() + 0, h0);
  WriteUint32BE(digest.data() + 4, h1);
  WriteUint32BE(digest.data() + 8, h2);
  WriteUint32BE(digest.data() + 12, h3);
  WriteUint32BE(digest.data() + 16, h4);
  return digest;
}

std::array<uint8_t, 20> Sha1(std::string_view data) noexcept {
  return Sha1(reinterpret_cast<const uint8_t*>(data.data()), data.size());
}

//-----------------------------------------------------------------------------
// Автономный Base64 (RFC 4648)
//-----------------------------------------------------------------------------

std::string Base64Encode(const uint8_t* data, size_t len) {
  static constexpr char kAlphabet[] =
      "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string out;
  out.reserve(((len + 2) / 3) * 4);
  size_t i = 0;
  while (i + 3 <= len) {
    uint32_t triple = (static_cast<uint32_t>(data[i]) << 16) |
                      (static_cast<uint32_t>(data[i + 1]) << 8) |
                      static_cast<uint32_t>(data[i + 2]);
    out.push_back(kAlphabet[(triple >> 18) & 0x3fU]);
    out.push_back(kAlphabet[(triple >> 12) & 0x3fU]);
    out.push_back(kAlphabet[(triple >> 6) & 0x3fU]);
    out.push_back(kAlphabet[triple & 0x3fU]);
    i += 3;
  }
  size_t rem = len - i;
  if (rem == 1) {
    uint32_t triple = static_cast<uint32_t>(data[i]) << 16;
    out.push_back(kAlphabet[(triple >> 18) & 0x3fU]);
    out.push_back(kAlphabet[(triple >> 12) & 0x3fU]);
    out.push_back('=');
    out.push_back('=');
  } else if (rem == 2) {
    uint32_t triple = (static_cast<uint32_t>(data[i]) << 16) |
                      (static_cast<uint32_t>(data[i + 1]) << 8);
    out.push_back(kAlphabet[(triple >> 18) & 0x3fU]);
    out.push_back(kAlphabet[(triple >> 12) & 0x3fU]);
    out.push_back(kAlphabet[(triple >> 6) & 0x3fU]);
    out.push_back('=');
  }
  return out;
}

std::string Base64Encode(std::string_view data) {
  return Base64Encode(reinterpret_cast<const uint8_t*>(data.data()),
                      data.size());
}

bool Base64Decode(std::string_view input, std::string& output) {
  auto val = [](unsigned char c) -> int {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
  };

  output.clear();
  uint32_t accum = 0;
  int bits = 0;
  for (unsigned char c : input) {
    if (c == '\r' || c == '\n' || c == ' ' || c == '\t') {
      continue;
    }
    if (c == '=') {
      break;
    }
    int v = val(c);
    if (v < 0) {
      return false;
    }
    accum = (accum << 6) | static_cast<uint32_t>(v);
    bits += 6;
    if (bits >= 8) {
      bits -= 8;
      output.push_back(static_cast<char>((accum >> bits) & 0xffU));
    }
  }
  return true;
}

std::string ComputeAcceptKey(std::string_view clientKey) {
  std::string combined;
  combined.reserve(clientKey.size() + 36);
  combined.append(clientKey);
  combined.append(kWebSocketGuid);
  auto digest = Sha1(combined);
  return Base64Encode(digest.data(), digest.size());
}

//-----------------------------------------------------------------------------
// Проверка UTF-8 (RFC 3629 / RFC 6455 §8.1)
//-----------------------------------------------------------------------------

bool IsValidUtf8(std::string_view s) noexcept {
  size_t i = 0;
  const size_t n = s.size();
  while (i < n) {
    uint8_t c = static_cast<uint8_t>(s[i]);
    if (c <= 0x7fU) {
      ++i;
      continue;
    }
    if (c >= 0xc2U && c <= 0xdfU) {
      if (i + 1 >= n) return false;
      uint8_t c1 = static_cast<uint8_t>(s[i + 1]);
      if ((c1 & 0xc0U) != 0x80U) return false;
      i += 2;
    } else if (c >= 0xe0U && c <= 0xefU) {
      if (i + 2 >= n) return false;
      uint8_t c1 = static_cast<uint8_t>(s[i + 1]);
      uint8_t c2 = static_cast<uint8_t>(s[i + 2]);
      if ((c1 & 0xc0U) != 0x80U || (c2 & 0xc0U) != 0x80U) return false;
      if (c == 0xe0U && c1 < 0xa0U) return false;  // overlong
      if (c == 0xedU && c1 >= 0xa0U) return false; // surrogates
      i += 3;
    } else if (c >= 0xf0U && c <= 0xf4U) {
      if (i + 3 >= n) return false;
      uint8_t c1 = static_cast<uint8_t>(s[i + 1]);
      uint8_t c2 = static_cast<uint8_t>(s[i + 2]);
      uint8_t c3 = static_cast<uint8_t>(s[i + 3]);
      if ((c1 & 0xc0U) != 0x80U || (c2 & 0xc0U) != 0x80U ||
          (c3 & 0xc0U) != 0x80U) {
        return false;
      }
      if (c == 0xf0U && c1 < 0x90U) return false;  // overlong
      if (c == 0xf4U && c1 > 0x8fU) return false;  // > U+10FFFF
      i += 4;
    } else {
      return false;
    }
  }
  return true;
}

//-----------------------------------------------------------------------------
// Рукопожатие
//-----------------------------------------------------------------------------

void BuildHandshakeRequest(const HandshakeRequestOptions& opts,
                           std::string_view secWebSocketKey,
                           std::string& buf) {
  buf.append("GET ");
  buf.append(opts.path.empty() ? "/" : opts.path);
  buf.append(" HTTP/1.1\r\n");
  buf.append("Host: ");
  buf.append(opts.hostHeader);
  buf.append("\r\n");
  buf.append("Upgrade: websocket\r\n");
  buf.append("Connection: Upgrade\r\n");
  buf.append("Sec-WebSocket-Key: ");
  buf.append(secWebSocketKey);
  buf.append("\r\n");
  buf.append("Sec-WebSocket-Version: 13\r\n");
  if (!opts.origin.empty()) {
    buf.append("Origin: ");
    buf.append(opts.origin);
    buf.append("\r\n");
  }
  if (!opts.protocols.empty()) {
    buf.append("Sec-WebSocket-Protocol: ");
    for (size_t i = 0; i < opts.protocols.size(); ++i) {
      if (i > 0) buf.append(", ");
      buf.append(opts.protocols[i]);
    }
    buf.append("\r\n");
  }
  if (!opts.extensions.empty()) {
    buf.append("Sec-WebSocket-Extensions: ");
    buf.append(opts.extensions);
    buf.append("\r\n");
  }
  if (!opts.extraHeaders.empty()) {
    buf.append(opts.extraHeaders);
  }
  buf.append("\r\n");
}

HandshakeCheckResult ValidateHandshakeResponse(
    const network::http::HttpResponseHead& head,
    const network::http::HttpHeaderArray& headers,
    std::string_view expectedAccept,
    const std::vector<std::string>& requestedProtocols) {
  using namespace network::http;
  HandshakeCheckResult result;
  if (head.Status() != 101) {
    result.error = HandshakeError::BadStatus;
    return result;
  }
  if (!headers.HasHeaderValue(headers::Upgrade, "websocket")) {
    result.error = HandshakeError::MissingUpgrade;
    return result;
  }
  if (!headers.HasHeaderValue(headers::Connection, "Upgrade")) {
    result.error = HandshakeError::MissingConnection;
    return result;
  }
  std::string respAccept;
  if (!Succeeded(headers.GetHeader(headers::Sec_WebSocket_Accept, respAccept)) ||
      respAccept != expectedAccept) {
    result.error = HandshakeError::AcceptMismatch;
    return result;
  }
  std::string respProto;
  if (Succeeded(headers.GetHeader(headers::Sec_WebSocket_Protocol, respProto)) &&
      !respProto.empty()) {
    bool matched = false;
    for (const auto& requested : requestedProtocols) {
      if (requested == respProto) {
        matched = true;
        break;
      }
    }
    if (!matched) {
      result.error = HandshakeError::ProtocolMismatch;
      return result;
    }
    result.selectedProtocol = respProto;
  }
  return result;
}

void BuildHandshakeResponse(std::string_view clientKey,
                            std::string_view selectedProtocol,
                            std::string& buf) {
  buf.append("HTTP/1.1 101 Switching Protocols\r\n");
  buf.append("Upgrade: websocket\r\n");
  buf.append("Connection: Upgrade\r\n");
  buf.append("Sec-WebSocket-Accept: ");
  buf.append(ComputeAcceptKey(clientKey));
  buf.append("\r\n");
  if (!selectedProtocol.empty()) {
    buf.append("Sec-WebSocket-Protocol: ");
    buf.append(selectedProtocol);
    buf.append("\r\n");
  }
  buf.append("\r\n");
}

//-----------------------------------------------------------------------------
// Маскирование и кодирование фреймов RFC 6455
//-----------------------------------------------------------------------------

void ApplyMask(uint32_t mask, uint8_t* data, size_t len) noexcept {
  if (!data || len == 0) {
    return;
  }
  uint32_t m = mask;
  for (size_t i = 0; i < len; ++i) {
    data[i] ^= static_cast<uint8_t>((m >> 24) & 0xffU);
    m = RotateLeft32(m, 8);
  }
}

void EncodeFrame(const Frame& frame, bool isServerSide, std::string& out,
                 uint32_t forceMask, uint64_t maxPayload) {
  if (frame.payload.size() > maxPayload) {
    return;
  }
  uint8_t b0 = static_cast<uint8_t>(frame.opcode);
  if (frame.fin) b0 |= kFinalFragBit;
  if (frame.rsv1) b0 |= kRsv1Bit;
  if (frame.rsv2) b0 |= kRsv2Bit;
  if (frame.rsv3) b0 |= kRsv3Bit;

  bool maskBit = isServerSide ? false : true;

  std::vector<uint8_t> hdr;
  hdr.push_back(b0);
  uint64_t len = frame.payload.size();
  if (len < 126) {
    hdr.push_back(static_cast<uint8_t>(len | (maskBit ? kMaskBit : 0)));
  } else if (len <= 0xffffULL) {
    hdr.push_back(static_cast<uint8_t>(126 | (maskBit ? kMaskBit : 0)));
    hdr.push_back(static_cast<uint8_t>((len >> 8) & 0xff));
    hdr.push_back(static_cast<uint8_t>(len & 0xff));
  } else {
    hdr.push_back(static_cast<uint8_t>(127 | (maskBit ? kMaskBit : 0)));
    uint8_t lenBuf[8];
    WriteUint64BE(lenBuf, len);
    hdr.insert(hdr.end(), lenBuf, lenBuf + 8);
  }

  uint32_t mask = 0;
  if (maskBit) {
    mask = (forceMask != 0) ? forceMask : NextNonZeroMask();
    uint8_t maskBytes[4];
    WriteUint32BE(maskBytes, mask);
    hdr.insert(hdr.end(), maskBytes, maskBytes + 4);
  }

  out.append(reinterpret_cast<const char*>(hdr.data()), hdr.size());

  if (maskBit && !frame.payload.empty()) {
    size_t start = out.size();
    out.append(frame.payload);
    ApplyMask(mask, reinterpret_cast<uint8_t*>(out.data() + start),
              frame.payload.size());
  } else {
    out.append(frame.payload);
  }
}

void EncodeTextFrame(std::string_view text, bool isServerSide, std::string& out,
                     bool fin, uint32_t forceMask) {
  Frame f;
  f.fin = fin;
  f.opcode = Opcode::Text;
  f.payload.assign(text);
  EncodeFrame(f, isServerSide, out, forceMask);
}

void EncodeBinaryFrame(std::string_view data, bool isServerSide,
                       std::string& out, bool fin, uint32_t forceMask) {
  Frame f;
  f.fin = fin;
  f.opcode = Opcode::Binary;
  f.payload.assign(data);
  EncodeFrame(f, isServerSide, out, forceMask);
}

void EncodePingFrame(std::string_view payload, bool isServerSide,
                     std::string& out, uint32_t forceMask) {
  Frame f;
  f.fin = true;
  f.opcode = Opcode::Ping;
  f.payload.assign(payload.substr(0, std::min<size_t>(payload.size(), 125)));
  EncodeFrame(f, isServerSide, out, forceMask);
}

void EncodePongFrame(std::string_view payload, bool isServerSide,
                     std::string& out, uint32_t forceMask) {
  Frame f;
  f.fin = true;
  f.opcode = Opcode::Pong;
  f.payload.assign(payload.substr(0, std::min<size_t>(payload.size(), 125)));
  EncodeFrame(f, isServerSide, out, forceMask);
}

void EncodeCloseFrame(uint16_t code, std::string_view reason,
                      bool isServerSide, std::string& out, uint32_t forceMask) {
  Frame f;
  f.fin = true;
  f.opcode = Opcode::Close;
  if (code != CLOSE_NO_STATUS) {
    uint8_t buf[2];
    WriteUint16BE(buf, code);
    f.payload.append(reinterpret_cast<const char*>(buf), 2);
    // Причина ограничена 123 байтами (125 - 2 байта кода).
    if (reason.size() > 123) {
      reason = reason.substr(0, 123);
    }
    f.payload.append(reason);
  }
  EncodeFrame(f, isServerSide, out, forceMask);
}

//-----------------------------------------------------------------------------
// FrameDecoder
//-----------------------------------------------------------------------------

FrameDecoder::FrameDecoder(bool isServerSide, uint64_t maxMessageSize)
    : mIsServerSide(isServerSide), mMaxMessageSize(maxMessageSize) {}

void FrameDecoder::Reset(bool isServerSide) {
  mIsServerSide = isServerSide;
  mBuffer.clear();
  mReadOffset = 0;
  mFragmentActive = false;
  mFragmentOpcode = Opcode::Continuation;
  mFragmentPayload.clear();
  mCurrentMask = 0;
  mClosed = false;
}

void FrameDecoder::CompactBuffer() {
  if (mReadOffset == 0) return;
  if (mReadOffset >= mBuffer.size()) {
    mBuffer.clear();
    mReadOffset = 0;
  } else if (mReadOffset > 4096) {
    mBuffer.erase(0, mReadOffset);
    mReadOffset = 0;
  }
}

FrameError FrameDecoder::Feed(std::string_view bytes,
                              std::vector<DecodedMessage>& outMessages,
                              std::string& autoPongFrames) {
  mBuffer.append(bytes);
  const size_t availTotal = mBuffer.size();

  while (true) {
    size_t avail = availTotal - mReadOffset;
    if (avail < 2) {
      break;
    }
    const uint8_t* ptr =
        reinterpret_cast<const uint8_t*>(mBuffer.data() + mReadOffset);

    bool fin = (ptr[0] & kFinalFragBit) != 0;
    bool rsv1 = (ptr[0] & kRsv1Bit) != 0;
    bool rsv2 = (ptr[0] & kRsv2Bit) != 0;
    bool rsv3 = (ptr[0] & kRsv3Bit) != 0;
    uint8_t rawOpcode = ptr[0] & kOpcodeBitsMask;
    bool maskBit = (ptr[1] & kMaskBit) != 0;
    uint64_t payloadLen = ptr[1] & kPayloadLengthBitsMask;

    size_t framingLen = 2 + (maskBit ? 4 : 0);
    if (payloadLen < 126) {
      if (avail < framingLen) break;
    } else if (payloadLen == 126) {
      framingLen += 2;
      if (avail < framingLen) break;
      payloadLen = ReadUint16BE(ptr + 2);
      if (payloadLen < 126) {
        // RFC 6455 §5.2: минимальное число байт для длины обязательно.
        return FrameError::NonMinimalLength;
      }
    } else {
      framingLen += 8;
      if (avail < framingLen) break;
      if (ptr[2] & 0x80U) {
        // RFC 6455 §5.2: старший бит 64-битной длины обязан быть 0.
        return FrameError::HighBit64BitLength;
      }
      payloadLen = ReadUint64BE(ptr + 2);
      if (payloadLen <= 0xffffULL) {
        return FrameError::NonMinimalLength;
      }
    }

    // Проверка ограничения на размер сообщения до чтения полезной нагрузки.
    uint64_t projected = payloadLen + mFragmentPayload.size();
    if (payloadLen > mMaxMessageSize || projected > mMaxMessageSize) {
      return FrameError::MessageTooLarge;
    }

    if (avail < framingLen + static_cast<size_t>(payloadLen)) {
      break;  // Ждём остаток фрейма.
    }

    if (!maskBit && mIsServerSide) {
      // Клиент обязан маскировать все фреймы (RFC 6455 §5.1).
      return FrameError::UnmaskedClientFrame;
    }

    uint32_t mask = 0;
    if (maskBit) {
      mask = ReadUint32BE(ptr + framingLen - 4);
      if (!mIsServerSide && mask == 0) {
        return FrameError::MaskedServerFrame;
      }
    }

    bool isControl = (rawOpcode & kControlFrameMask) != 0;
    if (isControl) {
      if (!fin) {
        return FrameError::FragmentedControlFrame;
      }
      if (payloadLen > kMaxControlPayload) {
        return FrameError::ControlFrameTooLarge;
      }
    }

    // У нас RSV1..3 не согласованы (без расширений), поэтому должны быть 0.
    if (rsv1 || rsv2 || rsv3) {
      return FrameError::UnexpectedReservedBits;
    }

    std::string payload(reinterpret_cast<const char*>(ptr + framingLen),
                        static_cast<size_t>(payloadLen));
    if (maskBit && !payload.empty()) {
      ApplyMask(mask, reinterpret_cast<uint8_t*>(payload.data()),
                payload.size());
    }

    mReadOffset += framingLen + static_cast<size_t>(payloadLen);

    // Проверка кодов операций (RFC 6455 §5.2).
    Opcode opcode{};
    switch (rawOpcode) {
      case 0x0: opcode = Opcode::Continuation; break;
      case 0x1: opcode = Opcode::Text; break;
      case 0x2: opcode = Opcode::Binary; break;
      case 0x8: opcode = Opcode::Close; break;
      case 0x9: opcode = Opcode::Ping; break;
      case 0xA: opcode = Opcode::Pong; break;
      default: return FrameError::UnknownOpcode;
    }

    if (mClosed) {
      // После закрытия входящие фреймы игнорируются (как mServerClosed в Gecko).
      continue;
    }

    if (isControl) {
      DecodedMessage msg;
      msg.fin = true;
      msg.mask = mask;

      if (opcode == Opcode::Close) {
        mClosed = true;
        msg.kind = DecodedMessage::Kind::Close;
        msg.closeCode = CLOSE_NO_STATUS;
        if (payload.size() == 1) {
          // Одно-байтное тело Close недопустимо (RFC 6455 §5.5.1).
          return FrameError::ClosePayloadInvalid;
        }
        if (payload.size() >= 2) {
          msg.closeCode = ReadUint16BE(
              reinterpret_cast<const uint8_t*>(payload.data()));
          if (payload.size() > 2) {
            msg.closeReason = payload.substr(2);
            if (!IsValidUtf8(msg.closeReason)) {
              return FrameError::InvalidUtf8;
            }
          }
        }
        msg.payload = payload;
        outMessages.push_back(std::move(msg));
      } else if (opcode == Opcode::Ping) {
        msg.kind = DecodedMessage::Kind::Ping;
        msg.payload = payload;
        // Автоматический Pong с тем же телом (порт GeneratePong).
        EncodePongFrame(payload, mIsServerSide, autoPongFrames, 0);
        msg.autoPongQueued = true;
        outMessages.push_back(std::move(msg));
      } else {
        // Pong
        msg.kind = DecodedMessage::Kind::Pong;
        msg.payload = payload;
        outMessages.push_back(std::move(msg));
      }
      // Control-фрейм вклинивается в активную фрагментацию и не сбрасывает её.
      continue;
    }

    // Обработка фрагментации data-фреймов (порт WebSocketChannel::ProcessInput).
    if (!mFragmentActive) {
      if (opcode == Opcode::Continuation) {
        // Continuation без начального фрагмента запрещён.
        return FrameError::UnexpectedContinuation;
      }
      if (fin) {
        // Одиночный (нефрагментированный) data-фрейм.
        if (opcode == Opcode::Text && !IsValidUtf8(payload)) {
          return FrameError::InvalidUtf8;
        }
        DecodedMessage msg;
        msg.kind = (opcode == Opcode::Text) ? DecodedMessage::Kind::Text
                                            : DecodedMessage::Kind::Binary;
        msg.fin = true;
        msg.mask = mask;
        msg.payload = std::move(payload);
        outMessages.push_back(std::move(msg));
      } else {
        mFragmentActive = true;
        mFragmentOpcode = opcode;
        mFragmentPayload = std::move(payload);
        mCurrentMask = mask;
      }
    } else {
      // Уже идёт сборка фрагментов: новый Text/Binary запрещён (вложенные
      // фрагменты).
      if (opcode != Opcode::Continuation) {
        return FrameError::NestedFragment;
      }
      mFragmentPayload.append(payload);
      if (fin) {
        if (mFragmentOpcode == Opcode::Text &&
            !IsValidUtf8(mFragmentPayload)) {
          return FrameError::InvalidUtf8;
        }
        DecodedMessage msg;
        msg.kind = (mFragmentOpcode == Opcode::Text)
                       ? DecodedMessage::Kind::Text
                       : DecodedMessage::Kind::Binary;
        msg.fin = true;
        msg.mask = mCurrentMask;
        msg.payload = std::move(mFragmentPayload);
        mFragmentActive = false;
        mFragmentOpcode = Opcode::Continuation;
        mFragmentPayload.clear();
        mCurrentMask = 0;
        outMessages.push_back(std::move(msg));
      }
    }
  }

  CompactBuffer();
  return FrameError::None;
}

}  // namespace network::websocket
