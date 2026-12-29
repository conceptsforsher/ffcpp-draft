/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

#include "network/http/http_header_array.hpp"

namespace network::http {

// Аналог nsHttpChunkedDecoder из netwerk/protocol/http/nsHttpChunkedDecoder.{h,cpp}.
// Потоковый декодер chunked transfer coding по RFC 9112 §7.1:
//
//   chunked-body   = *chunk
//                    last-chunk
//                    trailer-section
//                    CRLF
//
//   chunk          = chunk-size [ chunk-ext ] CRLF
//                    chunk-data CRLF
//   chunk-size     = 1*HEXDIG
//   last-chunk     = 1*("0") [ chunk-ext ] CRLF
//   trailer-section = *( field-line CRLF )
class ChunkedDecoder {
 public:
  // Максимально допустимая длина строки chunk-size или trailer (включая всё
  // до LF), как в nsHttpChunkedDecoder::kMaxLineLength.
  static constexpr uint32_t kMaxLineLength = 16 * 1024;

  enum class Connection { Direct, Proxied };

  explicit ChunkedDecoder(Connection connection = Connection::Direct,
                          bool requireCRLF = true)
      : mConnection(connection), mRequireCRLF(requireCRLF) {}

  ~ChunkedDecoder() = default;

  bool ReachedEOF() const noexcept { return mReachedEOF; }

  // Точный порт nsHttpChunkedDecoder::HandleChunkedContent.
  // Читает данные из buf[0..count), перезаписывает полезную нагрузку (decoded
  // payload) в начало buf[0..*contentRead), оставшиеся необработанные байты
  // сдвигает в начало и сообщает их количество в *contentRemaining.
  [[nodiscard]] HttpStatus HandleChunkedContent(char* buf, uint32_t count,
                                                uint32_t* contentRead,
                                                uint32_t* contentRemaining);

  // Удобная обёртка над HandleChunkedContent для потокового декодирования из
  // std::string_view: возвращает декодированные байты payload, накапливая
  // хвосты (незавершённые строки / лишние байты после EOF) во внутреннем
  // буфере.
  [[nodiscard]] HttpStatus Feed(std::string_view data,
                                std::string& decodedOutput);

  // Разбор строки chunk-size (без терминатора строки). Возвращает nullopt при
  // ошибке или переполнении uint32_t. При strict=true отвергает управляющие
  // символы (кроме HTAB) в chunk-расширениях.
  static std::optional<uint32_t> ParseChunkSize(std::string_view line,
                                                bool strict);

  const HttpHeaderArray* Trailers() const noexcept { return mTrailers.get(); }
  HttpHeaderArray* Trailers() noexcept { return mTrailers.get(); }
  std::unique_ptr<HttpHeaderArray> TakeTrailers() noexcept {
    return std::move(mTrailers);
  }

  // Сколько байт payload ещё осталось дочитать в текущем chunk.
  uint32_t GetChunkRemaining() const noexcept { return mChunkRemaining; }

  // Был ли хотя бы один bare LF (без CR) в chunked-разметке.
  bool SawBareLF() const noexcept { return mSawBareLF; }

 private:
  [[nodiscard]] HttpStatus ParseChunkRemaining(const char* buf, uint32_t count,
                                               uint32_t* bytesConsumed);
  void RecordLineEndings() noexcept;

  std::unique_ptr<HttpHeaderArray> mTrailers;
  uint32_t mChunkRemaining{0};
  std::string mLineBuf;  // может содержать начало частичной строки
  bool mReachedEOF{false};
  bool mWaitEOF{false};
  // Данные текущего chunk прочитаны, теперь ожидается завершающий CRLF.
  bool mWaitChunkDataEnd{false};
  bool mSawBareLF{false};
  Connection mConnection{Connection::Direct};
  bool mRequireCRLF{true};
};

}  // namespace network::http
