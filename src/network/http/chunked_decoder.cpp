/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

// Трансляция netwerk/protocol/http/nsHttpChunkedDecoder.{h,cpp} на C++20.

#include "network/http/chunked_decoder.hpp"

#include <algorithm>
#include <cstring>

namespace network::http {

namespace {

bool IsHexDigit(unsigned char c) noexcept {
  return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') ||
         (c >= 'A' && c <= 'F');
}

uint32_t HexDigitValue(unsigned char c) noexcept {
  if (c >= '0' && c <= '9') return static_cast<uint32_t>(c - '0');
  if (c >= 'a' && c <= 'f') return static_cast<uint32_t>(c - 'a' + 10);
  return static_cast<uint32_t>(c - 'A' + 10);
}

}  // namespace

HttpStatus ChunkedDecoder::HandleChunkedContent(char* buf, uint32_t count,
                                                uint32_t* contentRead,
                                                uint32_t* contentRemaining) {
  if (!contentRead || !contentRemaining) {
    return HttpStatus::IllegalValue;
  }
  *contentRead = 0;
  *contentRemaining = 0;

  if (count > 0 && !buf) {
    return HttpStatus::IllegalValue;
  }

  while (count > 0) {
    if (mChunkRemaining > 0) {
      uint32_t amt = std::min(mChunkRemaining, count);
      count -= amt;
      mChunkRemaining -= amt;
      *contentRead += amt;
      buf += amt;
    } else if (mReachedEOF) {
      // Достигнут конец chunked-body; оставшиеся байты возвращаются вызывающей
      // стороне через contentRemaining (могут относиться к следующему сообщению
      // на keep-alive соединении).
      break;
    } else {
      uint32_t bytesConsumed = 0;
      HttpStatus rv = ParseChunkRemaining(buf, count, &bytesConsumed);
      if (!Succeeded(rv)) {
        return rv;
      }
      if (bytesConsumed > count) {
        return HttpStatus::Error;
      }
      count -= bytesConsumed;
      if (count > 0 && bytesConsumed > 0) {
        std::memmove(buf, buf + bytesConsumed, count);
      }
    }
  }

  *contentRemaining = count;
  return HttpStatus::Ok;
}

HttpStatus ChunkedDecoder::Feed(std::string_view data,
                                std::string& decodedOutput) {
  if (data.empty()) {
    return HttpStatus::Ok;
  }
  std::string work(data);
  size_t offset = 0;
  while (offset < work.size()) {
    char* ptr = work.data() + offset;
    uint32_t avail = static_cast<uint32_t>(work.size() - offset);
    uint32_t contentRead = 0;
    uint32_t contentRemaining = 0;
    HttpStatus rv =
        HandleChunkedContent(ptr, avail, &contentRead, &contentRemaining);
    if (!Succeeded(rv)) {
      return rv;
    }
    if (contentRead > 0) {
      decodedOutput.append(ptr, contentRead);
    }
    uint32_t consumed = avail - contentRemaining;
    offset += consumed;
    if (mReachedEOF) {
      // Всё оставшееся после EOF не принадлежит телу chunked-ответа.
      break;
    }
    if (consumed == 0) {
      break;
    }
  }
  return HttpStatus::Ok;
}

HttpStatus ChunkedDecoder::ParseChunkRemaining(const char* buf, uint32_t count,
                                               uint32_t* bytesConsumed) {
  *bytesConsumed = 0;

  const char* nl = static_cast<const char*>(std::memchr(buf, '\n', count));
  uint32_t lineLen = nl ? static_cast<uint32_t>(nl - buf) : count;

  if (lineLen > kMaxLineLength - mLineBuf.size()) {
    mLineBuf.clear();
    return HttpStatus::Error;
  }

  if (!nl) {
    // Сохраняем частичную строку (включая возможный хвостовой CR) и ждём
    // продолжения.
    *bytesConsumed = count;
    mLineBuf.append(buf, count);
    return HttpStatus::Ok;
  }

  *bytesConsumed = lineLen + 1;  // длина строки + LF

  std::string_view line;
  if (!mLineBuf.empty()) {
    mLineBuf.append(buf, lineLen);
    line = std::string_view(mLineBuf);
  } else {
    line = std::string_view(buf, lineLen);
  }

  // Очищаем mLineBuf при выходе (аналог MakeScopeExit).
  struct LineBufGuard {
    std::string& buf;
    ~LineBufGuard() { buf.clear(); }
  } guard{mLineBuf};

  // RFC 9112 §7.1 требует завершения каждой строки chunked-разметки через CRLF.
  if (!line.empty() && line.back() == '\r') {
    line.remove_suffix(1);
  } else {
    if (!mSawBareLF) {
      mSawBareLF = true;
      RecordLineEndings();
    }
    if (mRequireCRLF) {
      return HttpStatus::Error;
    }
  }

  // NUL недопустим в строке chunk-size или trailer (RFC 9110 §5.5).
  if (line.find('\0') != std::string_view::npos) {
    return HttpStatus::Error;
  }

  // Бэар CR (не в конце строки) недопустим в строгом режиме (RFC 9112 §2.2).
  if (mRequireCRLF && line.find('\r') != std::string_view::npos) {
    return HttpStatus::Error;
  }

  if (mWaitEOF) {
    if (!line.empty()) {
      // Разбор строки trailer-заголовка.
      if (mTrailers) {
        HeaderAtom hdr;
        std::string originalName;
        std::string val;
        if (HttpHeaderArray::ParseHeaderLine(line, &hdr, &originalName,
                                             &val)) {
          // В nsHttpChunkedDecoder сохраняются только Server-Timing trailers
          // для телеметрии, но мы сохраняем все валидные trailer-заголовки
          // (совместимо с RFC 9110 §6.5.1 и удобно для вызовов).
          (void)mTrailers->SetHeaderFromNet(hdr, originalName, val, true);
        }
      } else {
        auto arr = std::make_unique<HttpHeaderArray>();
        HeaderAtom hdr;
        std::string originalName;
        std::string val;
        if (HttpHeaderArray::ParseHeaderLine(line, &hdr, &originalName,
                                             &val)) {
          (void)arr->SetHeaderFromNet(hdr, originalName, val, true);
        }
        mTrailers = std::move(arr);
      }
    } else {
      mWaitEOF = false;
      mReachedEOF = true;
      if (!mSawBareLF) {
        RecordLineEndings();
      }
    }
  } else if (mWaitChunkDataEnd) {
    if (!line.empty()) {
      return HttpStatus::Error;
    }
    mWaitChunkDataEnd = false;
  } else {
    std::optional<uint32_t> size = ParseChunkSize(line, mRequireCRLF);
    if (!size.has_value()) {
      return HttpStatus::Error;
    }
    mChunkRemaining = *size;
    if (mChunkRemaining == 0) {
      mWaitEOF = true;
    } else {
      mWaitChunkDataEnd = true;
    }
  }

  return HttpStatus::Ok;
}

void ChunkedDecoder::RecordLineEndings() noexcept {
  // В Gecko здесь инкрементируется Glean-метрика
  // networking.http_chunked_line_endings по осям proxied/direct и
  // bare_lf/crlf. В автономной C++20-реализации состояние сохраняется в
  // mSawBareLF и mConnection.
  (void)mConnection;
}

std::optional<uint32_t> ChunkedDecoder::ParseChunkSize(std::string_view line,
                                                       bool strict) {
  // Расширения chunk игнорируются, но в строгом режиме не могут содержать
  // управляющих символов кроме HTAB.
  size_t semicolon = line.find(';');
  if (strict && semicolon != std::string_view::npos) {
    std::string_view ext = line.substr(semicolon + 1);
    for (unsigned char c : ext) {
      if ((c < 0x20 && c != '\t') || c == 0x7f) {
        return std::nullopt;
      }
    }
  }

  // Пробельные символы могут следовать после hex-цифр, но не предшествовать им.
  std::string_view size = (semicolon == std::string_view::npos)
                              ? line
                              : line.substr(0, semicolon);
  while (!size.empty() && (size.back() == ' ' || size.back() == '\t')) {
    size.remove_suffix(1);
  }
  if (size.empty()) {
    return std::nullopt;
  }

  uint64_t value = 0;
  for (unsigned char c : size) {
    if (!IsHexDigit(c)) {
      return std::nullopt;
    }
    value = (value << 4) | HexDigitValue(c);
    if (value > UINT32_MAX) {
      // Защита от переполнения 32-битного размера chunk.
      return std::nullopt;
    }
  }
  return static_cast<uint32_t>(value);
}

}  // namespace network::http
