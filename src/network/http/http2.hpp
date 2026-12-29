/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "network/http/hpack.hpp"
#include "network/http/http_head.hpp"

namespace network::http::http2 {

// Преамбула клиента HTTP/2 (RFC 9113 §3.4): "PRI * HTTP/2.0\r\n\r\nSM\r\n\r\n"
inline constexpr std::array<uint8_t, 24> kClientPreface = {
    0x50, 0x52, 0x49, 0x20, 0x2a, 0x20, 0x48, 0x54, 0x54, 0x50, 0x2f, 0x32,
    0x2e, 0x30, 0x0d, 0x0a, 0x0d, 0x0a, 0x53, 0x4d, 0x0d, 0x0a, 0x0d, 0x0a};

// Константы фрейминга HTTP/2 (из netwerk/protocol/http/Http2Session.h).
inline constexpr uint8_t kFrameHeaderBytes = 9;
inline constexpr uint32_t kDefaultRwin = 65535;
inline constexpr uint32_t kMaxFrameSizeLimit = 16384;       // 2^14
inline constexpr uint32_t kMaxAllowedFrameSize = 16777215;  // 2^24 - 1
inline constexpr uint32_t kMaxWindowSize = 0x7fffffffU;     // 2^31 - 1

// Флаги фреймов.
inline constexpr uint8_t kFlag_END_STREAM = 0x01;
inline constexpr uint8_t kFlag_ACK = 0x01;
inline constexpr uint8_t kFlag_END_HEADERS = 0x04;
inline constexpr uint8_t kFlag_END_PUSH_PROMISE = 0x04;
inline constexpr uint8_t kFlag_PADDED = 0x08;
inline constexpr uint8_t kFlag_PRIORITY = 0x20;

// Идентификаторы настроек SETTINGS (RFC 9113 §6.5.2).
inline constexpr uint16_t SETTINGS_HEADER_TABLE_SIZE = 1;
inline constexpr uint16_t SETTINGS_ENABLE_PUSH = 2;
inline constexpr uint16_t SETTINGS_MAX_CONCURRENT_STREAMS = 3;
inline constexpr uint16_t SETTINGS_INITIAL_WINDOW_SIZE = 4;
inline constexpr uint16_t SETTINGS_MAX_FRAME_SIZE = 5;
inline constexpr uint16_t SETTINGS_MAX_HEADER_LIST_SIZE = 6;
inline constexpr uint16_t SETTINGS_ENABLE_CONNECT_PROTOCOL = 8;

// Перечисление типов фреймов (все 10 базовых типов RFC 9113 §6).
enum class FrameType : uint8_t {
  DATA = 0x0,
  HEADERS = 0x1,
  PRIORITY = 0x2,
  RST_STREAM = 0x3,
  SETTINGS = 0x4,
  PUSH_PROMISE = 0x5,
  PING = 0x6,
  GOAWAY = 0x7,
  WINDOW_UPDATE = 0x8,
  CONTINUATION = 0x9,
  ALTSVC = 0x0A,
  PRIORITY_UPDATE = 0x10,
  UNKNOWN = 0xFF,
};

// Коды ошибок HTTP/2 (RFC 9113 §7).
enum class ErrorCode : uint32_t {
  NO_ERROR = 0x0,
  PROTOCOL_ERROR = 0x1,
  INTERNAL_ERROR = 0x2,
  FLOW_CONTROL_ERROR = 0x3,
  SETTINGS_TIMEOUT_ERROR = 0x4,
  STREAM_CLOSED_ERROR = 0x5,
  FRAME_SIZE_ERROR = 0x6,
  REFUSED_STREAM_ERROR = 0x7,
  CANCEL_ERROR = 0x8,
  COMPRESSION_ERROR = 0x9,
  CONNECT_ERROR = 0xA,
  ENHANCE_YOUR_CALM = 0xB,
  INADEQUATE_SECURITY = 0xC,
  HTTP_1_1_REQUIRED = 0xD,
};

struct FrameHeader {
  uint32_t length{0};
  FrameType type{FrameType::DATA};
  uint8_t flags{0};
  uint32_t streamId{0};
};

// Кодирование 9-байтного заголовка фрейма HTTP/2 в dest[0..8].
void EncodeFrameHeader(uint8_t* dest, uint32_t length, FrameType type,
                       uint8_t flags, uint32_t streamId) noexcept;

// Декодирование 9-байтного заголовка фрейма HTTP/2 из src[0..8].
FrameHeader DecodeFrameHeader(const uint8_t* src) noexcept;

// Сборка готового фрейма (заголовок + полезная нагрузка) в out.
void EncodeFrame(FrameType type, uint8_t flags, uint32_t streamId,
                 std::string_view payload, std::string& out);

//-----------------------------------------------------------------------------
// Http2Stream — состояние одного потока HTTP/2 (RFC 9113 §5.1) и его окна
// управления потоком (аналог Http2StreamBase/Http2Stream из Gecko).
//-----------------------------------------------------------------------------
class Http2Stream {
 public:
  // Состояния потока по RFC 9113 §5.1.
  enum class State : uint8_t {
    Idle,
    ReservedLocal,
    ReservedRemote,
    Open,
    HalfClosedLocal,
    HalfClosedRemote,
    Closed,
  };

  struct DataChunk {
    bool endStream{false};
    std::vector<uint8_t> payload;
  };

  Http2Stream(uint32_t streamId, int64_t initialSendWindow,
              int64_t initialRecvWindow, State initialState = State::Open);

  uint32_t StreamId() const noexcept { return mStreamId; }
  State GetState() const noexcept { return mState; }
  void SetState(State s) noexcept { mState = s; }

  // Управление окнами потока.
  int64_t SendWindow() const noexcept { return mSendWindow; }
  int64_t RecvWindow() const noexcept { return mRecvWindow; }
  uint64_t LocalUnacked() const noexcept { return mRecvUnacked; }

  void UpdateSendWindow(int64_t delta) noexcept { mSendWindow += delta; }
  void AdjustSendWindow(int64_t delta) noexcept { mSendWindow += delta; }
  bool ConsumeSendWindow(uint32_t bytes) noexcept;
  bool CanSend(uint32_t bytes) const noexcept {
    return mSendWindow >= static_cast<int64_t>(bytes);
  }

  bool ConsumeRecvWindow(uint32_t bytes) noexcept;
  void ReplenishRecvWindow(uint32_t bytes) noexcept {
    mRecvWindow += bytes;
    mRecvUnacked = (mRecvUnacked > bytes) ? (mRecvUnacked - bytes) : 0;
  }

  // Флаги и сведения о потоке.
  bool SentEndStream() const noexcept { return mSentEndStream; }
  void SetSentEndStream(bool v = true) noexcept { mSentEndStream = v; }
  bool RecvEndStream() const noexcept { return mRecvEndStream; }
  void SetRecvEndStream(bool v = true) noexcept { mRecvEndStream = v; }
  bool RecvReset() const noexcept { return mRecvReset; }
  void SetRecvReset(bool v = true) noexcept { mRecvReset = v; }
  bool SentReset() const noexcept { return mSentReset; }
  void SetSentReset(bool v = true) noexcept { mSentReset = v; }
  bool AllHeadersReceived() const noexcept { return mAllHeadersReceived; }
  void SetAllHeadersReceived(bool v = true) noexcept { mAllHeadersReceived = v; }
  bool Closed() const noexcept { return mState == State::Closed; }

  std::optional<ErrorCode> ResetErrorCode() const noexcept {
    return mResetError;
  }
  void SetResetErrorCode(ErrorCode code) noexcept { mResetError = code; }

  // Приём данных DATA-фрейма и ответных заголовков.
  void AppendData(const uint8_t* data, size_t len, bool endStream);
  void SetResponseHeaders(const hpack::HpackDecoder::DecodeResult& decoded);
  void SetTrailers(const hpack::HpackDecoder::DecodeResult& decoded);

  const HttpResponseHead& ResponseHead() const noexcept { return mResponseHead; }
  HttpResponseHead& MutableResponseHead() noexcept { return mResponseHead; }
  const std::vector<uint8_t>& ResponseBody() const noexcept {
    return mResponseBody;
  }
  const std::vector<DataChunk>& DataChunks() const noexcept { return mDataChunks; }
  const std::string& RequestMethod() const noexcept { return mRequestMethod; }
  void SetRequestMethod(std::string m) { mRequestMethod = std::move(m); }
  const std::string& RequestPath() const noexcept { return mRequestPath; }
  void SetRequestPath(std::string p) { mRequestPath = std::move(p); }
  const std::string& RequestHost() const noexcept { return mRequestHost; }
  void SetRequestHost(std::string h) { mRequestHost = std::move(h); }
  const std::string& RequestScheme() const noexcept { return mRequestScheme; }
  void SetRequestScheme(std::string s) { mRequestScheme = std::move(s); }
  const std::vector<std::pair<std::string, std::string>>& Trailers()
      const noexcept {
    return mTrailers;
  }

  // Автоматический переход состояния при отправке/получении END_STREAM или
  // RST_STREAM (с проверкой допустимости).
  bool OnSendHeaders(bool endStream, bool isTrailers) noexcept;
  bool OnSendData(bool endStream) noexcept;
  bool OnRecvHeaders(bool endStream, bool isTrailers) noexcept;
  bool OnRecvData(bool endStream) noexcept;
  bool OnSendRstStream() noexcept;
  bool OnRecvRstStream(ErrorCode code) noexcept;

 private:
  uint32_t mStreamId{0};
  State mState{State::Open};
  int64_t mSendWindow{kDefaultRwin};
  int64_t mRecvWindow{kDefaultRwin};
  uint64_t mRecvUnacked{0};
  bool mSentEndStream{false};
  bool mRecvEndStream{false};
  bool mRecvReset{false};
  bool mSentReset{false};
  bool mAllHeadersReceived{false};
  std::optional<ErrorCode> mResetError;

  std::string mRequestMethod;
  std::string mRequestPath;
  std::string mRequestHost;
  std::string mRequestScheme;

  HttpResponseHead mResponseHead;
  std::vector<DataChunk> mDataChunks;
  std::vector<uint8_t> mResponseBody;
  std::vector<std::pair<std::string, std::string>> mTrailers;
};

//-----------------------------------------------------------------------------
// Http2Session — движок HTTP/2-сессии (трансляция Http2Session из Gecko)
//-----------------------------------------------------------------------------
class Http2Session {
 public:
  enum class Role : uint8_t { Client, Server };

  explicit Http2Session(Role role = Role::Client);
  ~Http2Session() = default;

  Role GetRole() const noexcept { return mRole; }

  // Формирование стартовой последовательности клиента: magic preface + SETTINGS.
  void BuildClientPreface(std::string& out,
                          const std::vector<std::pair<uint16_t, uint32_t>>&
                              localSettings = {});

  // Регистрация локального потока (выделяет следующий поток ID: нечётный для
  // клиента, чётный для сервера).
  std::optional<uint32_t> AllocateStreamId();

  // Высокоуровневое открытие клиентского потока и отправка HEADERS (+
  // CONTINUATION) с HPACK-кодированием. Возвращает ID потока.
  std::optional<uint32_t> OpenClientStream(const HttpRequestHead& request,
                                           bool endStream,
                                           std::string& outbound);

  // Приём и обработка входящих байт с сети. Генерирует ответные фреймы
  // (SETTINGS ACK, PING ACK, RST_STREAM, WINDOW_UPDATE) в outbound.
  [[nodiscard]] HttpStatus Feed(std::string_view bytes, std::string& outbound);

  // Отправка отдельных фреймов (публичные билдеры для тестирования и
  // использования).
  void SendHeaders(uint32_t streamId, std::string_view hpackBlock,
                   bool endStream, bool priority, uint32_t depStreamId,
                   uint8_t weight, bool exclusive, std::string& out) const;
  size_t SendData(uint32_t streamId, std::string_view data, bool endStream,
                  std::string& out);
  void SendSettings(
      const std::vector<std::pair<uint16_t, uint32_t>>& settings,
      std::string& out) const;
  void SendSettingsAck(std::string& out) const;
  void SendPing(std::string_view opaque8, bool ack, std::string& out) const;
  void SendGoAway(uint32_t lastStreamId, ErrorCode errorCode,
                  std::string_view debugData, std::string& out) const;
  void SendRstStream(uint32_t streamId, ErrorCode errorCode,
                     std::string& out) const;
  void SendWindowUpdate(uint32_t streamId, uint32_t increment,
                        std::string& out) const;
  void SendPriority(uint32_t streamId, uint32_t depStreamId, uint8_t weight,
                    bool exclusive, std::string& out) const;
  void SendPushPromise(uint32_t streamId, uint32_t promisedStreamId,
                       std::string_view hpackBlock, std::string& out) const;

  // Доступ к потокам и состоянию сессии.
  Http2Stream* FindStream(uint32_t streamId);
  const Http2Stream* FindStream(uint32_t streamId) const;
  const std::map<uint32_t, std::unique_ptr<Http2Stream>>& Streams() const {
    return mStreams;
  }

  bool ShouldGoAway() const noexcept { return mShouldGoAway; }
  uint32_t GoAwayId() const noexcept { return mGoAwayId; }
  std::optional<ErrorCode> PeerGoAwayCode() const noexcept {
    return mPeerGoAwayCode;
  }
  std::optional<ErrorCode> SessionErrorCode() const noexcept {
    return mSessionError;
  }
  bool IsSessionError() const noexcept { return mSessionError.has_value(); }

  int64_t ConnSendWindow() const noexcept { return mConnSendWindow; }
  int64_t ConnRecvWindow() const noexcept { return mConnRecvWindow; }
  uint64_t ConnRecvUnacked() const noexcept { return mConnRecvUnacked; }

  uint32_t PeerMaxFrameSize() const noexcept { return mPeerMaxFrameSize; }
  uint32_t PeerMaxConcurrentStreams() const noexcept {
    return mPeerMaxConcurrentStreams;
  }
  int64_t PeerInitialWindow() const noexcept { return mPeerInitialWindow; }
  int64_t LocalInitialWindow() const noexcept { return mLocalInitialWindow; }
  uint32_t LocalHeaderTableSize() const noexcept {
    return mDecoder.MaxAllowedTableSize();
  }
  bool ReceivedPeerSettings() const noexcept { return mReceivedPeerSettings; }
  bool PeerSettingsAcked() const noexcept { return mPeerSettingsAcked; }
  uint32_t PingAckCount() const noexcept { return mPingAckCount; }

  hpack::HpackEncoder& Encoder() noexcept { return mEncoder; }
  hpack::HpackDecoder& Decoder() noexcept { return mDecoder; }

 private:
  void ReplenishConnectionWindowIfNeeded(uint32_t dataLen,
                                        std::string& outbound);
  void ProcessHeaderBlock(std::string& outbound);
  HttpStatus FailSession(ErrorCode code) noexcept;

  HttpStatus HandleDataFrame(const FrameHeader& hdr, std::string_view payload,
                             std::string& outbound);
  HttpStatus HandleHeadersFrame(const FrameHeader& hdr,
                                std::string_view payload,
                                std::string& outbound);
  HttpStatus HandlePriorityFrame(const FrameHeader& hdr,
                                 std::string_view payload,
                                 std::string& outbound);
  HttpStatus HandleRstStreamFrame(const FrameHeader& hdr,
                                  std::string_view payload,
                                  std::string& outbound);
  HttpStatus HandleSettingsFrame(const FrameHeader& hdr,
                                 std::string_view payload,
                                 std::string& outbound);
  HttpStatus HandlePushPromiseFrame(const FrameHeader& hdr,
                                    std::string_view payload,
                                    std::string& outbound);
  HttpStatus HandlePingFrame(const FrameHeader& hdr,
                             std::string_view payload,
                             std::string& outbound);
  HttpStatus HandleGoAwayFrame(const FrameHeader& hdr,
                               std::string_view payload,
                               std::string& outbound);
  HttpStatus HandleWindowUpdateFrame(const FrameHeader& hdr,
                                     std::string_view payload,
                                     std::string& outbound);
  HttpStatus HandleContinuationFrame(const FrameHeader& hdr,
                                     std::string_view payload,
                                     std::string& outbound);

  Role mRole{Role::Client};

  uint32_t mNextStreamId{1};
  uint32_t mLastPeerStreamId{0};
  uint32_t mPeerMaxConcurrentStreams{100};
  uint32_t mPeerMaxFrameSize{kMaxFrameSizeLimit};
  uint32_t mPeerMaxHeaderListSize{0};
  int64_t mPeerInitialWindow{kDefaultRwin};
  int64_t mLocalInitialWindow{kDefaultRwin};
  int64_t mConnSendWindow{kDefaultRwin};
  int64_t mConnRecvWindow{kDefaultRwin};
  uint64_t mConnRecvUnacked{0};
  uint32_t mLocalHeaderTableSize{hpack::kDefaultTableSize};
  bool mPeerEnablePush{true};

  bool mShouldGoAway{false};
  uint32_t mGoAwayId{0};
  std::optional<ErrorCode> mPeerGoAwayCode;
  std::optional<ErrorCode> mSessionError;
  bool mReceivedPeerSettings{false};
  bool mPeerSettingsAcked{false};
  bool mWaitingForPeerSettingsAck{false};
  uint32_t mPingAckCount{0};
  bool mHeaderTableSizeUpdateRequired{false};

  std::map<uint32_t, std::unique_ptr<Http2Stream>> mStreams;
  hpack::HpackEncoder mEncoder;
  hpack::HpackDecoder mDecoder;

  // Буферы инкрементального разбора фреймов и сборки блоков заголовков.
  std::string mInputBuffer;
  std::string mHeaderBlockBuffer;
  uint32_t mExpectContinuationStreamId{0};
  uint32_t mPendingHeaderStreamId{0};
  bool mPendingHeaderEndStream{false};
  bool mPendingHeaderIsPush{false};
  bool mExpectingClientPreface{true};

  // Ожидаемый ответ на GOAWAY/WAITING_FOR_SETTINGS и пр.
  size_t mTotalFramesReceived{0};
};

}  // namespace network::http::http2
