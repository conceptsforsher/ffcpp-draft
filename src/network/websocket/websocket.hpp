/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "network/http/http_head.hpp"

namespace network::websocket {

// Константы протокола RFC 6455 (соответствуют WebSocketChannel.h / nsIWebSocketFrame).
inline constexpr uint8_t kFinalFragBit = 0x80;
inline constexpr uint8_t kRsv1Bit = 0x40;
inline constexpr uint8_t kRsv2Bit = 0x20;
inline constexpr uint8_t kRsv3Bit = 0x10;
inline constexpr uint8_t kOpcodeBitsMask = 0x0F;
inline constexpr uint8_t kMaskBit = 0x80;
inline constexpr uint8_t kPayloadLengthBitsMask = 0x7F;
inline constexpr uint8_t kControlFrameMask = 0x08;
inline constexpr size_t kMaxControlPayload = 125;
inline constexpr uint64_t kDefaultMaxMessageSize = 16 * 1024 * 1024;
inline constexpr const char* kWebSocketGuid =
    "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";

// Коды закрытия соединения (RFC 6455 §7.4.1).
inline constexpr uint16_t CLOSE_NORMAL = 1000;
inline constexpr uint16_t CLOSE_GOING_AWAY = 1001;
inline constexpr uint16_t CLOSE_PROTOCOL_ERROR = 1002;
inline constexpr uint16_t CLOSE_UNSUPPORTED_DATA = 1003;
inline constexpr uint16_t CLOSE_NO_STATUS = 1005;
inline constexpr uint16_t CLOSE_ABNORMAL = 1006;
inline constexpr uint16_t CLOSE_INVALID_PAYLOAD = 1007;
inline constexpr uint16_t CLOSE_POLICY_VIOLATION = 1008;
inline constexpr uint16_t CLOSE_TOO_LARGE = 1009;
inline constexpr uint16_t CLOSE_MANDATORY_EXTENSION = 1010;
inline constexpr uint16_t CLOSE_INTERNAL_ERROR = 1011;
inline constexpr uint16_t CLOSE_TLS_FAILED = 1015;

// Опкоды фреймов RFC 6455 §5.2.
enum class Opcode : uint8_t {
  Continuation = 0x0,
  Text = 0x1,
  Binary = 0x2,
  Close = 0x8,
  Ping = 0x9,
  Pong = 0xA,
};

// Автономная реализация SHA-1 (RFC 3174), 20 байт дайджеста.
std::array<uint8_t, 20> Sha1(const uint8_t* data, size_t len) noexcept;
std::array<uint8_t, 20> Sha1(std::string_view data) noexcept;

// Автономный Base64 кодек (RFC 4648).
std::string Base64Encode(const uint8_t* data, size_t len);
std::string Base64Encode(std::string_view data);
bool Base64Decode(std::string_view input, std::string& output);

// Вычисление Sec-WebSocket-Accept по RFC 6455 §1.3 / §4.2.2
// (точный порт CalculateWebSocketHashedSecret из WebSocketChannel.cpp).
std::string ComputeAcceptKey(std::string_view clientKey);

// Проверка корректности UTF-8 (RFC 3629 / RFC 6455 §8.1).
bool IsValidUtf8(std::string_view s) noexcept;

//-----------------------------------------------------------------------------
// Рукопожатие (Handshake)
//-----------------------------------------------------------------------------

struct HandshakeRequestOptions {
  std::string hostHeader;   // например "example.com" или "127.0.0.1:8080"
  std::string path{"/"};    // например "/chat?room=1"
  std::string origin;       // опционально
  std::vector<std::string> protocols;  // Sec-WebSocket-Protocol
  std::string extensions;   // например "permessage-deflate"
  std::string extraHeaders; // дополнительные заголовки в формате "K: V\r\n"
};

// Формирование HTTP/1.1 Upgrade-запроса WebSocket в buf (без тела).
void BuildHandshakeRequest(const HandshakeRequestOptions& opts,
                           std::string_view secWebSocketKey,
                           std::string& buf);

enum class HandshakeError : uint8_t {
  None,
  BadStatus,
  MissingUpgrade,
  MissingConnection,
  AcceptMismatch,
  ProtocolMismatch,
};

struct HandshakeCheckResult {
  HandshakeError error{HandshakeError::None};
  std::string selectedProtocol;

  bool Ok() const noexcept { return error == HandshakeError::None; }
};

// Валидация Upgrade-ответа сервера (порт WebSocketChannel::OnStartRequest).
HandshakeCheckResult ValidateHandshakeResponse(
    const network::http::HttpResponseHead& head,
    const network::http::HttpHeaderArray& headers,
    std::string_view expectedAccept,
    const std::vector<std::string>& requestedProtocols);

// Построение статусного ответа 101 Switching Protocols от сервера.
void BuildHandshakeResponse(std::string_view clientKey,
                            std::string_view selectedProtocol,
                            std::string& buf);

//-----------------------------------------------------------------------------
// Фреймы RFC 6455 §5.2 и маскирование
//-----------------------------------------------------------------------------

struct Frame {
  bool fin{true};
  bool rsv1{false};
  bool rsv2{false};
  bool rsv3{false};
  Opcode opcode{Opcode::Text};
  bool masked{false};
  uint32_t mask{0};
  std::string payload;
};

// Применение 4-байтной маски RFC 6455 §5.3 (порт WebSocketChannel::ApplyMask).
void ApplyMask(uint32_t mask, uint8_t* data, size_t len) noexcept;

// Кодирование одного фрейма в out. Если isServerSide == false (клиент),
// фрейм маскируется 4-байтным ключом (если forceMask == 0, генерируется
// псевдослучайный ненулевой ключ на основе xorshift).
void EncodeFrame(const Frame& frame, bool isServerSide, std::string& out,
                 uint32_t forceMask = 0, uint64_t maxPayload = UINT64_MAX);

// Удобное кодирование фрейма данных / ping / pong / close.
void EncodeTextFrame(std::string_view text, bool isServerSide, std::string& out,
                     bool fin = true, uint32_t forceMask = 0);
void EncodeBinaryFrame(std::string_view data, bool isServerSide,
                       std::string& out, bool fin = true,
                       uint32_t forceMask = 0);
void EncodePingFrame(std::string_view payload, bool isServerSide,
                     std::string& out, uint32_t forceMask = 0);
void EncodePongFrame(std::string_view payload, bool isServerSide,
                     std::string& out, uint32_t forceMask = 0);
void EncodeCloseFrame(uint16_t code, std::string_view reason,
                      bool isServerSide, std::string& out,
                      uint32_t forceMask = 0);

// Разбор события, выдаваемый декодером потоковых фреймов.
struct DecodedMessage {
  enum class Kind : uint8_t { Text, Binary, Ping, Pong, Close };
  Kind kind{Kind::Binary};
  bool fin{true};
  uint32_t mask{0};
  std::string payload;
  uint16_t closeCode{CLOSE_NO_STATUS};
  std::string closeReason;
  bool autoPongQueued{false};
};

enum class FrameError : uint8_t {
  None,
  NonMinimalLength,
  HighBit64BitLength,
  UnmaskedClientFrame,
  MaskedServerFrame,
  FragmentedControlFrame,
  ControlFrameTooLarge,
  UnknownOpcode,
  UnexpectedReservedBits,
  NestedFragment,
  UnexpectedContinuation,
  InvalidUtf8,
  ClosePayloadInvalid,
  MessageTooLarge,
  TruncatedFrame,
};

// Потоковый декодер фреймов RFC 6455 (порт WebSocketChannel::ProcessInput).
// Поддерживает произвольное дробление сетевых чанков, сборку фрагментации
// (включая вклинивающиеся control-фреймы Ping/Pong/Close), проверку UTF-8,
// длины control-фреймов <= 125 и минимальности кодирования длины.
class FrameDecoder {
 public:
  explicit FrameDecoder(bool isServerSide = false,
                        uint64_t maxMessageSize = kDefaultMaxMessageSize);

  // Сброс состояния (как при реконнекте).
  void Reset(bool isServerSide);

  // Подача очередного чанка байт. Возвращает FrameError::None, если ошибки
  // нет, и заполняет outMessages всеми полностью разобранными сообщениями и
  // control-фреймами. При автоматическом ответе на Ping формирует Pong-фрейм
  // в autoPongFrames (если isServerSide=false, Pong замаскирован).
  [[nodiscard]] FrameError Feed(std::string_view bytes,
                                std::vector<DecodedMessage>& outMessages,
                                std::string& autoPongFrames);

  // Количество байт во внутреннем буфере (незавершённые фреймы/фрагменты).
  size_t BufferedBytes() const noexcept { return mBuffer.size() - mReadOffset; }

  // После Close-фрейма декодер игнорирует входящие фреймы (как mServerClosed).
  void MarkClosed() noexcept { mClosed = true; }
  bool IsClosed() const noexcept { return mClosed; }

 private:
  void CompactBuffer();

  bool mIsServerSide{false};
  uint64_t mMaxMessageSize{kDefaultMaxMessageSize};
  std::string mBuffer;
  size_t mReadOffset{0};

  // Состояние сборки фрагментированного сообщения.
  bool mFragmentActive{false};
  Opcode mFragmentOpcode{Opcode::Continuation};
  std::string mFragmentPayload;
  uint32_t mCurrentMask{0};

  bool mClosed{false};
};

}  // namespace network::websocket
