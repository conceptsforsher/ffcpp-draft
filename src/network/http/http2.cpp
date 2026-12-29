/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

// Трансляция netwerk/protocol/http/Http2Session.{h,cpp},
// Http2StreamBase.{h,cpp} и Http2Stream.{h,cpp} на C++20 (RFC 9113).

#include "network/http/http2.hpp"

#include <algorithm>
#include <cstring>

namespace network::http::http2 {

namespace {

uint16_t ReadUint16BE(const uint8_t* p) noexcept {
  return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8) |
                               static_cast<uint16_t>(p[1]));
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

// Порог автоматической отправки WINDOW_UPDATE (как kMinimumToAck в Gecko).
constexpr uint64_t kWindowUpdateThreshold = 32 * 1024;
// Максимальный размер заголовочного блока, собираемого из HEADERS +
// CONTINUATION (защита от неограниченного роста памяти).
constexpr size_t kMaxHeaderBlockSize = 1024 * 1024;

}  // namespace

//-----------------------------------------------------------------------------
// Фрейминг HTTP/2 (9-байтный заголовок + полезная нагрузка)
//-----------------------------------------------------------------------------

void EncodeFrameHeader(uint8_t* dest, uint32_t length, FrameType type,
                       uint8_t flags, uint32_t streamId) noexcept {
  uint32_t len24 = length & 0x00ffffffU;
  dest[0] = static_cast<uint8_t>((len24 >> 16) & 0xffU);
  dest[1] = static_cast<uint8_t>((len24 >> 8) & 0xffU);
  dest[2] = static_cast<uint8_t>(len24 & 0xffU);
  dest[3] = static_cast<uint8_t>(type);
  dest[4] = flags;
  WriteUint32BE(dest + 5, streamId & 0x7fffffffU);
}

FrameHeader DecodeFrameHeader(const uint8_t* src) noexcept {
  FrameHeader hdr;
  hdr.length = (static_cast<uint32_t>(src[0]) << 16) |
               (static_cast<uint32_t>(src[1]) << 8) |
               static_cast<uint32_t>(src[2]);
  uint8_t rawType = src[3];
  switch (rawType) {
    case 0x0: hdr.type = FrameType::DATA; break;
    case 0x1: hdr.type = FrameType::HEADERS; break;
    case 0x2: hdr.type = FrameType::PRIORITY; break;
    case 0x3: hdr.type = FrameType::RST_STREAM; break;
    case 0x4: hdr.type = FrameType::SETTINGS; break;
    case 0x5: hdr.type = FrameType::PUSH_PROMISE; break;
    case 0x6: hdr.type = FrameType::PING; break;
    case 0x7: hdr.type = FrameType::GOAWAY; break;
    case 0x8: hdr.type = FrameType::WINDOW_UPDATE; break;
    case 0x9: hdr.type = FrameType::CONTINUATION; break;
    case 0x0A: hdr.type = FrameType::ALTSVC; break;
    case 0x10: hdr.type = FrameType::PRIORITY_UPDATE; break;
    default: hdr.type = FrameType::UNKNOWN; break;
  }
  hdr.flags = src[4];
  hdr.streamId = ReadUint32BE(src + 5) & 0x7fffffffU;
  return hdr;
}

void EncodeFrame(FrameType type, uint8_t flags, uint32_t streamId,
                 std::string_view payload, std::string& out) {
  uint8_t hdr[kFrameHeaderBytes];
  EncodeFrameHeader(hdr, static_cast<uint32_t>(payload.size()), type, flags,
                    streamId);
  out.append(reinterpret_cast<const char*>(hdr), kFrameHeaderBytes);
  out.append(payload);
}

//-----------------------------------------------------------------------------
// Http2Stream — автомат состояний RFC 9113 §5.1 и окна потока
//-----------------------------------------------------------------------------

Http2Stream::Http2Stream(uint32_t streamId, int64_t initialSendWindow,
                         int64_t initialRecvWindow, State initialState)
    : mStreamId(streamId),
      mState(initialState),
      mSendWindow(initialSendWindow),
      mRecvWindow(initialRecvWindow) {}

bool Http2Stream::ConsumeSendWindow(uint32_t bytes) noexcept {
  if (mSendWindow < static_cast<int64_t>(bytes)) {
    return false;
  }
  mSendWindow -= static_cast<int64_t>(bytes);
  return true;
}

bool Http2Stream::ConsumeRecvWindow(uint32_t bytes) noexcept {
  if (mRecvWindow < static_cast<int64_t>(bytes)) {
    return false;
  }
  mRecvWindow -= static_cast<int64_t>(bytes);
  mRecvUnacked += bytes;
  return true;
}

void Http2Stream::AppendData(const uint8_t* data, size_t len, bool endStream) {
  DataChunk chunk;
  chunk.endStream = endStream;
  if (data && len > 0) {
    chunk.payload.assign(data, data + len);
    mResponseBody.insert(mResponseBody.end(), data, data + len);
  }
  mDataChunks.push_back(std::move(chunk));
}

void Http2Stream::SetResponseHeaders(
    const hpack::HpackDecoder::DecodeResult& decoded) {
  if (!decoded.method.empty()) {
    mRequestMethod = decoded.method;
  }
  if (!decoded.path.empty()) {
    mRequestPath = decoded.path;
  }
  if (!decoded.host.empty()) {
    mRequestHost = decoded.host;
  }
  if (!decoded.scheme.empty()) {
    mRequestScheme = decoded.scheme;
  }
  mResponseHead.Reset();
  if (!decoded.status.empty()) {
    uint16_t code = 200;
    uint32_t parsed = 0;
    bool ok = !decoded.status.empty();
    for (unsigned char c : decoded.status) {
      if (c < '0' || c > '9') {
        ok = false;
        break;
      }
      parsed = parsed * 10 + static_cast<uint32_t>(c - '0');
      if (parsed > 999) {
        ok = false;
        break;
      }
    }
    if (ok) {
      code = static_cast<uint16_t>(parsed);
    }
    std::string statusLine = "HTTP/2 " + std::to_string(code);
    (void)mResponseHead.ParseStatusLine(statusLine);
  }
  for (const auto& h : decoded.headers) {
    if (!h.name.empty() && h.name[0] == ':') {
      continue;
    }
    (void)mResponseHead.ParseHeaderLine(h.name + ": " + h.value);
  }
  (void)mResponseHead.ParseHeaderBlock("\r\n");
  mAllHeadersReceived = true;
}

void Http2Stream::SetTrailers(
    const hpack::HpackDecoder::DecodeResult& decoded) {
  for (const auto& h : decoded.headers) {
    if (!h.name.empty() && h.name[0] == ':') {
      continue;
    }
    mTrailers.emplace_back(h.name, h.value);
    (void)mResponseHead.ParseHeaderLine(h.name + ": " + h.value);
  }
}

bool Http2Stream::OnSendHeaders(bool endStream, bool isTrailers) noexcept {
  if (!isTrailers) {
    switch (mState) {
      case State::Idle:
        mState = endStream ? State::HalfClosedLocal : State::Open;
        break;
      case State::ReservedLocal:
        mState = endStream ? State::Closed : State::HalfClosedRemote;
        break;
      case State::Open:
        if (endStream) mState = State::HalfClosedLocal;
        break;
      case State::HalfClosedRemote:
        if (endStream) mState = State::Closed;
        break;
      case State::HalfClosedLocal:
      case State::ReservedRemote:
      case State::Closed:
        return false;
    }
    if (endStream) mSentEndStream = true;
    return true;
  }

  // Отправка trailers допустима только в Open или HalfClosedRemote и обязана
  // нести END_STREAM.
  if (!endStream) {
    return false;
  }
  if (mState == State::Open) {
    mState = State::HalfClosedLocal;
    mSentEndStream = true;
    return true;
  }
  if (mState == State::HalfClosedRemote) {
    mState = State::Closed;
    mSentEndStream = true;
    return true;
  }
  return false;
}

bool Http2Stream::OnSendData(bool endStream) noexcept {
  if (mState != State::Open && mState != State::HalfClosedRemote) {
    return false;
  }
  if (endStream) {
    mSentEndStream = true;
    mState = (mState == State::Open) ? State::HalfClosedLocal : State::Closed;
  }
  return true;
}

bool Http2Stream::OnRecvHeaders(bool endStream, bool isTrailers) noexcept {
  if (!isTrailers) {
    switch (mState) {
      case State::Idle:
        mState = endStream ? State::HalfClosedRemote : State::Open;
        break;
      case State::ReservedRemote:
        mState = endStream ? State::Closed : State::HalfClosedLocal;
        break;
      case State::Open:
        if (endStream) mState = State::HalfClosedRemote;
        break;
      case State::HalfClosedLocal:
        if (endStream) mState = State::Closed;
        break;
      case State::HalfClosedRemote:
      case State::ReservedLocal:
      case State::Closed:
        return false;
    }
    if (endStream) mRecvEndStream = true;
    return true;
  }

  // Trailer-блок заголовков обязан иметь END_STREAM (RFC 9113 §8.1).
  if (!endStream) {
    return false;
  }
  if (mState == State::Open) {
    mState = State::HalfClosedRemote;
    mRecvEndStream = true;
    return true;
  }
  if (mState == State::HalfClosedLocal) {
    mState = State::Closed;
    mRecvEndStream = true;
    return true;
  }
  return false;
}

bool Http2Stream::OnRecvData(bool endStream) noexcept {
  if (mState != State::Open && mState != State::HalfClosedLocal) {
    return false;
  }
  if (endStream) {
    mRecvEndStream = true;
    mState = (mState == State::Open) ? State::HalfClosedRemote : State::Closed;
  }
  return true;
}

bool Http2Stream::OnSendRstStream() noexcept {
  if (mState == State::Idle) {
    return false;
  }
  mSentReset = true;
  mState = State::Closed;
  return true;
}

bool Http2Stream::OnRecvRstStream(ErrorCode code) noexcept {
  if (mState == State::Idle) {
    return false;
  }
  mRecvReset = true;
  mResetError = code;
  mState = State::Closed;
  return true;
}

//-----------------------------------------------------------------------------
// Http2Session
//-----------------------------------------------------------------------------

Http2Session::Http2Session(Role role)
    : mRole(role),
      mNextStreamId(role == Role::Client ? 1 : 2),
      mEncoder(hpack::kDefaultTableSize),
      mDecoder(hpack::kDefaultTableSize) {}

void Http2Session::BuildClientPreface(
    std::string& out,
    const std::vector<std::pair<uint16_t, uint32_t>>& localSettings) {
  out.append(reinterpret_cast<const char*>(kClientPreface.data()),
             kClientPreface.size());
  SendSettings(localSettings, out);
  mWaitingForPeerSettingsAck = true;
}

std::optional<uint32_t> Http2Session::AllocateStreamId() {
  if (mNextStreamId == 0 || mNextStreamId > kMaxWindowSize) {
    return std::nullopt;
  }
  uint32_t id = mNextStreamId;
  if (mNextStreamId > kMaxWindowSize - 2) {
    mNextStreamId = 0;
  } else {
    mNextStreamId += 2;
  }
  return id;
}

std::optional<uint32_t> Http2Session::OpenClientStream(
    const HttpRequestHead& request, bool endStream, std::string& outbound) {
  if (mRole != Role::Client || mSessionError.has_value()) {
    return std::nullopt;
  }
  std::string authority;
  if (!Succeeded(request.GetHeader(headers::Host, authority)) ||
      authority.empty()) {
    return std::nullopt;
  }

  std::string method = request.Method();
  std::string path = request.Path();
  if (path.empty()) {
    path = "/";
  }
  std::string scheme = request.IsHTTPS() ? "https" : "http";

  std::string flatReq;
  request.FlattenComplete(flatReq, false);

  std::string hpackBlock;
  mEncoder.EncodeHttpRequestBlock(flatReq, method, path, authority, scheme, "",
                                  false, hpackBlock, true);

  bool putEndStream = endStream;
  if (!putEndStream) {
    if (method == "GET" || method == "HEAD") {
      putEndStream = true;
    } else if (mEncoder.ParsedContentLength() == 0 &&
               method != "POST" && method != "PUT" && method != "CONNECT") {
      putEndStream = true;
    }
  }

  auto streamIdOpt = AllocateStreamId();
  if (!streamIdOpt.has_value()) {
    return std::nullopt;
  }
  uint32_t streamId = *streamIdOpt;

  auto stream = std::make_unique<Http2Stream>(streamId, mPeerInitialWindow,
                                              mLocalInitialWindow,
                                              Http2Stream::State::Idle);
  stream->SetRequestMethod(method);
  stream->SetRequestPath(path);
  stream->SetRequestHost(authority);
  stream->SetRequestScheme(scheme);
  (void)stream->OnSendHeaders(putEndStream, false);
  mStreams[streamId] = std::move(stream);

  SendHeaders(streamId, hpackBlock, putEndStream, /*priority=*/true,
              /*depStreamId=*/0, /*weight=*/15, /*exclusive=*/false, outbound);
  return streamId;
}

void Http2Session::SendHeaders(uint32_t streamId, std::string_view hpackBlock,
                               bool endStream, bool priority,
                               uint32_t depStreamId, uint8_t weight,
                               bool exclusive, std::string& out) const {
  const size_t maxFrame = mPeerMaxFrameSize > 5 ? mPeerMaxFrameSize : 16379;
  const size_t priorityBytes = priority ? 5 : 0;
  const size_t firstChunkMax = maxFrame - priorityBytes;

  size_t total = hpackBlock.size();
  size_t remaining = total;
  size_t offset = 0;
  bool first = true;

  do {
    size_t chunkLen = first ? std::min(remaining, firstChunkMax)
                            : std::min(remaining, maxFrame);
    bool last = (remaining - chunkLen == 0);

    uint8_t flags = 0;
    if (first) {
      if (endStream) flags |= kFlag_END_STREAM;
      if (priority) flags |= kFlag_PRIORITY;
    }
    if (last) {
      flags |= kFlag_END_HEADERS;
    }

    std::string payload;
    payload.reserve(chunkLen + priorityBytes);
    if (first && priority) {
      uint8_t prio[5];
      uint32_t dep = depStreamId & 0x7fffffffU;
      if (exclusive) dep |= 0x80000000U;
      WriteUint32BE(prio, dep);
      prio[4] = weight;
      payload.append(reinterpret_cast<const char*>(prio), 5);
    }
    if (chunkLen > 0) {
      payload.append(hpackBlock.substr(offset, chunkLen));
    }

    EncodeFrame(first ? FrameType::HEADERS : FrameType::CONTINUATION, flags,
                streamId, payload, out);

    offset += chunkLen;
    remaining -= chunkLen;
    first = false;
  } while (remaining > 0 || first);
}

size_t Http2Session::SendData(uint32_t streamId, std::string_view data,
                              bool endStream, std::string& out) {
  if (streamId == 0 || data.empty()) {
    if (data.empty() && streamId != 0) {
      // Пустой DATA-фрейм с END_STREAM допустим (например для POST с 0 body).
      auto it = mStreams.find(streamId);
      if (endStream && it != mStreams.end()) {
        if (!it->second->OnSendData(true)) {
          return 0;
        }
      }
      uint8_t flags = endStream ? kFlag_END_STREAM : 0;
      EncodeFrame(FrameType::DATA, flags, streamId, {}, out);
    }
    return 0;
  }

  auto it = mStreams.find(streamId);
  if (it == mStreams.end()) {
    return 0;
  }
  Http2Stream* stream = it->second.get();
  if (stream->Closed() || stream->SentEndStream()) {
    return 0;
  }

  size_t offset = 0;
  size_t totalSent = 0;
  while (offset < data.size()) {
    int64_t connAvail = mConnSendWindow;
    int64_t streamAvail = stream->SendWindow();
    if (connAvail <= 0 || streamAvail <= 0) {
      break;
    }
    size_t frameAvail = mPeerMaxFrameSize;
    int64_t flowAvail = std::min(connAvail, streamAvail);
    size_t chunk = static_cast<size_t>(
        std::min<int64_t>(static_cast<int64_t>(data.size() - offset),
                          std::min<int64_t>(static_cast<int64_t>(frameAvail),
                                            flowAvail)));
    if (chunk == 0) {
      break;
    }
    bool isLast = (offset + chunk == data.size());
    bool putEnd = isLast && endStream;
    if (!stream->ConsumeSendWindow(static_cast<uint32_t>(chunk))) {
      break;
    }
    mConnSendWindow -= static_cast<int64_t>(chunk);
    if (putEnd) {
      (void)stream->OnSendData(true);
    }
    uint8_t flags = putEnd ? kFlag_END_STREAM : 0;
    EncodeFrame(FrameType::DATA, flags, streamId, data.substr(offset, chunk),
                out);
    offset += chunk;
    totalSent += chunk;
    if (putEnd) {
      break;
    }
  }
  return totalSent;
}

void Http2Session::SendSettings(
    const std::vector<std::pair<uint16_t, uint32_t>>& settings,
    std::string& out) const {
  std::string payload;
  payload.reserve(settings.size() * 6);
  for (const auto& [id, value] : settings) {
    uint8_t entry[6];
    WriteUint16BE(entry, id);
    WriteUint32BE(entry + 2, value);
    payload.append(reinterpret_cast<const char*>(entry), 6);
  }
  EncodeFrame(FrameType::SETTINGS, 0, 0, payload, out);
}

void Http2Session::SendSettingsAck(std::string& out) const {
  EncodeFrame(FrameType::SETTINGS, kFlag_ACK, 0, {}, out);
}

void Http2Session::SendPing(std::string_view opaque8, bool ack,
                            std::string& out) const {
  std::string payload(opaque8.substr(0, std::min<size_t>(opaque8.size(), 8)));
  payload.resize(8, '\0');
  EncodeFrame(FrameType::PING, ack ? kFlag_ACK : 0, 0, payload, out);
}

void Http2Session::SendGoAway(uint32_t lastStreamId, ErrorCode errorCode,
                              std::string_view debugData,
                              std::string& out) const {
  std::string payload;
  payload.reserve(8 + debugData.size());
  uint8_t prefix[8];
  WriteUint32BE(prefix, lastStreamId & 0x7fffffffU);
  WriteUint32BE(prefix + 4, static_cast<uint32_t>(errorCode));
  payload.append(reinterpret_cast<const char*>(prefix), 8);
  payload.append(debugData);
  EncodeFrame(FrameType::GOAWAY, 0, 0, payload, out);
}

void Http2Session::SendRstStream(uint32_t streamId, ErrorCode errorCode,
                                 std::string& out) const {
  uint8_t payload[4];
  WriteUint32BE(payload, static_cast<uint32_t>(errorCode));
  EncodeFrame(FrameType::RST_STREAM, 0, streamId,
              std::string_view(reinterpret_cast<const char*>(payload), 4), out);
}

void Http2Session::SendWindowUpdate(uint32_t streamId, uint32_t increment,
                                    std::string& out) const {
  uint8_t payload[4];
  WriteUint32BE(payload, increment & 0x7fffffffU);
  EncodeFrame(FrameType::WINDOW_UPDATE, 0, streamId,
              std::string_view(reinterpret_cast<const char*>(payload), 4), out);
}

void Http2Session::SendPriority(uint32_t streamId, uint32_t depStreamId,
                                uint8_t weight, bool exclusive,
                                std::string& out) const {
  uint8_t payload[5];
  uint32_t dep = depStreamId & 0x7fffffffU;
  if (exclusive) dep |= 0x80000000U;
  WriteUint32BE(payload, dep);
  payload[4] = weight;
  EncodeFrame(FrameType::PRIORITY, 0, streamId,
              std::string_view(reinterpret_cast<const char*>(payload), 5), out);
}

void Http2Session::SendPushPromise(uint32_t streamId, uint32_t promisedStreamId,
                                   std::string_view hpackBlock,
                                   std::string& out) const {
  std::string payload;
  payload.reserve(4 + hpackBlock.size());
  uint8_t prefix[4];
  WriteUint32BE(prefix, promisedStreamId & 0x7fffffffU);
  payload.append(reinterpret_cast<const char*>(prefix), 4);
  payload.append(hpackBlock);
  EncodeFrame(FrameType::PUSH_PROMISE, kFlag_END_PUSH_PROMISE, streamId, payload,
              out);
}

Http2Stream* Http2Session::FindStream(uint32_t streamId) {
  auto it = mStreams.find(streamId);
  return (it == mStreams.end()) ? nullptr : it->second.get();
}

const Http2Stream* Http2Session::FindStream(uint32_t streamId) const {
  auto it = mStreams.find(streamId);
  return (it == mStreams.end()) ? nullptr : it->second.get();
}

HttpStatus Http2Session::FailSession(ErrorCode code) noexcept {
  mSessionError = code;
  mShouldGoAway = true;
  return HttpStatus::Error;
}

//-----------------------------------------------------------------------------
// Разбор входящего потока байт
//-----------------------------------------------------------------------------

HttpStatus Http2Session::Feed(std::string_view bytes,
                              std::string& outbound) {
  if (mSessionError.has_value()) {
    return HttpStatus::Error;
  }
  mInputBuffer.append(bytes);

  // Сервер ожидает 24-байтную преамбулу клиента перед фреймами.
  if (mRole == Role::Server && mExpectingClientPreface) {
    if (mInputBuffer.size() < kClientPreface.size()) {
      return HttpStatus::Ok;
    }
    if (std::memcmp(mInputBuffer.data(), kClientPreface.data(),
                    kClientPreface.size()) != 0) {
      return FailSession(ErrorCode::PROTOCOL_ERROR);
    }
    mInputBuffer.erase(0, kClientPreface.size());
    mExpectingClientPreface = false;
  }

  size_t offset = 0;
  while (mInputBuffer.size() - offset >= kFrameHeaderBytes) {
    const uint8_t* hdrPtr =
        reinterpret_cast<const uint8_t*>(mInputBuffer.data() + offset);
    FrameHeader hdr = DecodeFrameHeader(hdrPtr);

    // Проверка MAX_FRAME_SIZE для входящих кадров (RFC 9113 §4.2).
    if (hdr.length > kMaxFrameSizeLimit) {
      return FailSession(ErrorCode::FRAME_SIZE_ERROR);
    }

    if (mInputBuffer.size() - offset <
        static_cast<size_t>(kFrameHeaderBytes) + hdr.length) {
      break;  // Ждём остаток полезной нагрузки фрейма.
    }

    std::string_view payload(
        mInputBuffer.data() + offset + kFrameHeaderBytes, hdr.length);
    offset += kFrameHeaderBytes + hdr.length;
    ++mTotalFramesReceived;

    // RFC 9113 §6.10: после HEADERS/PUSH_PROMISE без END_HEADERS следующий фрейм
    // обязан быть CONTINUATION на том же потоке.
    if (mExpectContinuationStreamId != 0) {
      if (hdr.type != FrameType::CONTINUATION ||
          hdr.streamId != mExpectContinuationStreamId) {
        return FailSession(ErrorCode::PROTOCOL_ERROR);
      }
    }

    HttpStatus rv = HttpStatus::Ok;
    switch (hdr.type) {
      case FrameType::DATA:
        rv = HandleDataFrame(hdr, payload, outbound);
        break;
      case FrameType::HEADERS:
        rv = HandleHeadersFrame(hdr, payload, outbound);
        break;
      case FrameType::PRIORITY:
        rv = HandlePriorityFrame(hdr, payload, outbound);
        break;
      case FrameType::RST_STREAM:
        rv = HandleRstStreamFrame(hdr, payload, outbound);
        break;
      case FrameType::SETTINGS:
        rv = HandleSettingsFrame(hdr, payload, outbound);
        break;
      case FrameType::PUSH_PROMISE:
        rv = HandlePushPromiseFrame(hdr, payload, outbound);
        break;
      case FrameType::PING:
        rv = HandlePingFrame(hdr, payload, outbound);
        break;
      case FrameType::GOAWAY:
        rv = HandleGoAwayFrame(hdr, payload, outbound);
        break;
      case FrameType::WINDOW_UPDATE:
        rv = HandleWindowUpdateFrame(hdr, payload, outbound);
        break;
      case FrameType::CONTINUATION:
        rv = HandleContinuationFrame(hdr, payload, outbound);
        break;
      case FrameType::ALTSVC:
      case FrameType::PRIORITY_UPDATE:
      case FrameType::UNKNOWN:
        // Неизвестные расширения игнорируются (RFC 9113 §4.1).
        break;
    }
    if (!Succeeded(rv)) {
      mInputBuffer.erase(0, offset);
      return rv;
    }
  }

  if (offset > 0) {
    mInputBuffer.erase(0, offset);
  }
  return HttpStatus::Ok;
}

HttpStatus Http2Session::HandleDataFrame(const FrameHeader& hdr,
                                         std::string_view payload,
                                         std::string& outbound) {
  if (hdr.streamId == 0) {
    return FailSession(ErrorCode::PROTOCOL_ERROR);
  }

  // Разбор padding (RFC 9113 §6.1).
  size_t dataStart = 0;
  size_t padLen = 0;
  if (hdr.flags & kFlag_PADDED) {
    if (payload.empty()) {
      return FailSession(ErrorCode::FRAME_SIZE_ERROR);
    }
    padLen = static_cast<uint8_t>(payload[0]);
    dataStart = 1;
    if (dataStart + padLen > payload.size()) {
      return FailSession(ErrorCode::PROTOCOL_ERROR);
    }
  }
  size_t dataLen = payload.size() - dataStart - padLen;
  std::string_view data = payload.substr(dataStart, dataLen);
  bool endStream = (hdr.flags & kFlag_END_STREAM) != 0;

  // Поток может быть Idle (ошибка соединения PROTOCOL_ERROR) либо Closed и т.д.
  auto it = mStreams.find(hdr.streamId);
  if (it == mStreams.end()) {
    if ((mRole == Role::Client && (hdr.streamId & 1U) == 1U) ||
        (mRole == Role::Server && (hdr.streamId & 1U) == 0U)) {
      // Неизвестный/закрытый поток.
      SendRstStream(hdr.streamId, ErrorCode::STREAM_CLOSED_ERROR, outbound);
      return HttpStatus::Ok;
    }
    if (hdr.streamId >= mNextStreamId && mRole == Role::Client) {
      return FailSession(ErrorCode::PROTOCOL_ERROR);
    }
    SendRstStream(hdr.streamId, ErrorCode::STREAM_CLOSED_ERROR, outbound);
    return HttpStatus::Ok;
  }

  Http2Stream* stream = it->second.get();
  if (stream->GetState() == Http2Stream::State::Idle) {
    return FailSession(ErrorCode::PROTOCOL_ERROR);
  }
  if (stream->GetState() == Http2Stream::State::Closed ||
      stream->GetState() == Http2Stream::State::HalfClosedRemote) {
    SendRstStream(hdr.streamId, ErrorCode::STREAM_CLOSED_ERROR, outbound);
    return HttpStatus::Ok;
  }
  if (stream->GetState() == Http2Stream::State::ReservedLocal ||
      stream->GetState() == Http2Stream::State::ReservedRemote) {
    SendRstStream(hdr.streamId, ErrorCode::PROTOCOL_ERROR, outbound);
    return HttpStatus::Ok;
  }

  // Проверка управления потоком (RFC 9113 §6.9).
  uint32_t flowLen = static_cast<uint32_t>(payload.size());
  if (static_cast<int64_t>(flowLen) > stream->RecvWindow()) {
    SendRstStream(hdr.streamId, ErrorCode::FLOW_CONTROL_ERROR, outbound);
    return HttpStatus::Ok;
  }
  if (static_cast<int64_t>(flowLen) > mConnRecvWindow) {
    return FailSession(ErrorCode::FLOW_CONTROL_ERROR);
  }

  (void)stream->ConsumeRecvWindow(flowLen);
  mConnRecvWindow -= static_cast<int64_t>(flowLen);
  mConnRecvUnacked += flowLen;

  if (!stream->OnRecvData(endStream)) {
    return HttpStatus::Ok;
  }
  stream->AppendData(reinterpret_cast<const uint8_t*>(data.data()), data.size(),
                     endStream);

  // При необходимости отсылаем WINDOW_UPDATE на поток и соединение.
  if (stream->LocalUnacked() >= kWindowUpdateThreshold) {
    uint32_t inc = static_cast<uint32_t>(stream->LocalUnacked());
    SendWindowUpdate(hdr.streamId, inc, outbound);
    stream->ReplenishRecvWindow(inc);
  }
  if (mConnRecvUnacked >= kWindowUpdateThreshold) {
    uint32_t inc = static_cast<uint32_t>(mConnRecvUnacked);
    SendWindowUpdate(0, inc, outbound);
    mConnRecvWindow += static_cast<int64_t>(inc);
    mConnRecvUnacked -= inc;
  }

  return HttpStatus::Ok;
}

HttpStatus Http2Session::HandleHeadersFrame(const FrameHeader& hdr,
                                            std::string_view payload,
                                            std::string& outbound) {
  if (hdr.streamId == 0) {
    return FailSession(ErrorCode::PROTOCOL_ERROR);
  }

  size_t pos = 0;
  size_t padLen = 0;
  if (hdr.flags & kFlag_PADDED) {
    if (payload.empty()) {
      return FailSession(ErrorCode::FRAME_SIZE_ERROR);
    }
    padLen = static_cast<uint8_t>(payload[0]);
    pos = 1;
  }

  uint32_t depStreamId = 0;
  if (hdr.flags & kFlag_PRIORITY) {
    if (payload.size() - pos < 5) {
      return FailSession(ErrorCode::FRAME_SIZE_ERROR);
    }
    const uint8_t* p = reinterpret_cast<const uint8_t*>(payload.data() + pos);
    depStreamId = ReadUint32BE(p) & 0x7fffffffU;
    pos += 5;
  }

  if (pos + padLen > payload.size()) {
    return FailSession(ErrorCode::PROTOCOL_ERROR);
  }
  size_t blockLen = payload.size() - pos - padLen;
  std::string_view blockFragment = payload.substr(pos, blockLen);

  // Самозависимость потока в приоритете запрещена (RFC 9113 §5.3.1).
  if ((hdr.flags & kFlag_PRIORITY) && depStreamId == hdr.streamId) {
    SendRstStream(hdr.streamId, ErrorCode::PROTOCOL_ERROR, outbound);
    return HttpStatus::Ok;
  }

  // Обновление ID последнего клиентского потока на сервере при приёме нового потока.
  if (mRole == Role::Server) {
    if (hdr.streamId > mLastPeerStreamId) {
      if ((hdr.streamId & 1U) == 0) {
        return FailSession(ErrorCode::PROTOCOL_ERROR);
      }
      mLastPeerStreamId = hdr.streamId;
      auto stream = std::make_unique<Http2Stream>(
          hdr.streamId, mPeerInitialWindow, mLocalInitialWindow,
          Http2Stream::State::Idle);
      mStreams[hdr.streamId] = std::move(stream);
    }
  } else {
    // Клиент не может принимать HEADERS на чётных (push) потоках без
    // PUSH_PROMISE.
    if ((hdr.streamId & 1U) == 0 && mStreams.find(hdr.streamId) == mStreams.end()) {
      // Всё равно сохраняем и декодируем блок заголовков для синхронизации
      // HPACK-таблицы, затем сбрасываем поток.
      SendRstStream(hdr.streamId, ErrorCode::PROTOCOL_ERROR, outbound);
    }
  }

  mHeaderBlockBuffer.clear();
  if (mHeaderBlockBuffer.size() + blockFragment.size() > kMaxHeaderBlockSize) {
    return FailSession(ErrorCode::ENHANCE_YOUR_CALM);
  }
  mHeaderBlockBuffer.append(blockFragment);

  mPendingHeaderStreamId = hdr.streamId;
  mPendingHeaderEndStream = (hdr.flags & kFlag_END_STREAM) != 0;
  mPendingHeaderIsPush = false;

  if (hdr.flags & kFlag_END_HEADERS) {
    mExpectContinuationStreamId = 0;
    ProcessHeaderBlock(outbound);
  } else {
    mExpectContinuationStreamId = hdr.streamId;
  }
  return HttpStatus::Ok;
}

HttpStatus Http2Session::HandleContinuationFrame(const FrameHeader& hdr,
                                                 std::string_view payload,
                                                 std::string& outbound) {
  if (hdr.streamId == 0) {
    return FailSession(ErrorCode::PROTOCOL_ERROR);
  }
  if (mExpectContinuationStreamId != hdr.streamId) {
    return FailSession(ErrorCode::PROTOCOL_ERROR);
  }
  if (mHeaderBlockBuffer.size() + payload.size() > kMaxHeaderBlockSize) {
    return FailSession(ErrorCode::ENHANCE_YOUR_CALM);
  }
  mHeaderBlockBuffer.append(payload);

  if (hdr.flags & kFlag_END_HEADERS) {
    mExpectContinuationStreamId = 0;
    ProcessHeaderBlock(outbound);
  }
  return HttpStatus::Ok;
}

void Http2Session::ProcessHeaderBlock(std::string& outbound) {
  hpack::HpackDecoder::DecodeResult decoded;
  bool ok = mDecoder.DecodeHeaderBlock(mHeaderBlockBuffer, decoded);
  mHeaderBlockBuffer.clear();

  if (!ok && decoded.compressionError) {
    (void)FailSession(ErrorCode::COMPRESSION_ERROR);
    return;
  }

  uint32_t streamId = mPendingHeaderStreamId;
  bool endStream = mPendingHeaderEndStream;
  bool isPush = mPendingHeaderIsPush;

  if (isPush) {
    if (mRole == Role::Client && !mPeerEnablePush) {
      SendRstStream(streamId, ErrorCode::PROTOCOL_ERROR, outbound);
      return;
    }
    auto it = mStreams.find(streamId);
    if (it != mStreams.end()) {
      it->second->SetResponseHeaders(decoded);
      (void)it->second->OnRecvHeaders(endStream, false);
    }
    return;
  }

  auto it = mStreams.find(streamId);
  if (it == mStreams.end()) {
    if (!decoded.streamError && streamId >= mNextStreamId) {
      SendRstStream(streamId, ErrorCode::PROTOCOL_ERROR, outbound);
    }
    return;
  }

  Http2Stream* stream = it->second.get();
  if (decoded.compressionError) {
    (void)FailSession(ErrorCode::COMPRESSION_ERROR);
    return;
  }
  if (decoded.streamError) {
    ErrorCode code = decoded.connectionBasedAuth
                         ? ErrorCode::HTTP_1_1_REQUIRED
                         : ErrorCode::PROTOCOL_ERROR;
    SendRstStream(streamId, code, outbound);
    (void)stream->OnRecvRstStream(code);
    return;
  }

  bool isTrailers = stream->AllHeadersReceived();
  if (isTrailers) {
    if (!endStream) {
      // Trailer-блок без END_STREAM недопустим (RFC 9113 §8.1).
      SendRstStream(streamId, ErrorCode::PROTOCOL_ERROR, outbound);
      (void)stream->OnRecvRstStream(ErrorCode::PROTOCOL_ERROR);
      return;
    }
    if (!stream->OnRecvHeaders(true, true)) {
      SendRstStream(streamId, ErrorCode::STREAM_CLOSED_ERROR, outbound);
      return;
    }
    stream->SetTrailers(decoded);
    return;
  }

  // Проверяем валидность перехода состояния.
  if (!stream->OnRecvHeaders(endStream, false)) {
    SendRstStream(streamId, ErrorCode::STREAM_CLOSED_ERROR, outbound);
    return;
  }

  if (mRole == Role::Client && decoded.status.empty()) {
    SendRstStream(streamId, ErrorCode::PROTOCOL_ERROR, outbound);
    (void)stream->OnRecvRstStream(ErrorCode::PROTOCOL_ERROR);
    return;
  }

  stream->SetResponseHeaders(decoded);
}

HttpStatus Http2Session::HandlePriorityFrame(const FrameHeader& hdr,
                                             std::string_view payload,
                                             std::string& outbound) {
  if (hdr.streamId == 0) {
    return FailSession(ErrorCode::PROTOCOL_ERROR);
  }
  if (payload.size() != 5) {
    SendRstStream(hdr.streamId, ErrorCode::FRAME_SIZE_ERROR, outbound);
    return HttpStatus::Ok;
  }
  const uint8_t* p = reinterpret_cast<const uint8_t*>(payload.data());
  uint32_t dep = ReadUint32BE(p) & 0x7fffffffU;
  if (dep == hdr.streamId) {
    SendRstStream(hdr.streamId, ErrorCode::PROTOCOL_ERROR, outbound);
  }
  return HttpStatus::Ok;
}

HttpStatus Http2Session::HandleRstStreamFrame(const FrameHeader& hdr,
                                              std::string_view payload,
                                              std::string& outbound) {
  if (hdr.streamId == 0) {
    return FailSession(ErrorCode::PROTOCOL_ERROR);
  }
  if (payload.size() != 4) {
    return FailSession(ErrorCode::FRAME_SIZE_ERROR);
  }
  uint32_t rawCode =
      ReadUint32BE(reinterpret_cast<const uint8_t*>(payload.data()));
  ErrorCode code = static_cast<ErrorCode>(rawCode);
  auto it = mStreams.find(hdr.streamId);
  if (it == mStreams.end()) {
    if (hdr.streamId >= mNextStreamId && mRole == Role::Client) {
      return FailSession(ErrorCode::PROTOCOL_ERROR);
    }
    return HttpStatus::Ok;
  }
  Http2Stream* stream = it->second.get();
  if (stream->GetState() == Http2Stream::State::Idle) {
    return FailSession(ErrorCode::PROTOCOL_ERROR);
  }
  (void)stream->OnRecvRstStream(code);
  (void)outbound;
  return HttpStatus::Ok;
}

HttpStatus Http2Session::HandleSettingsFrame(const FrameHeader& hdr,
                                             std::string_view payload,
                                             std::string& outbound) {
  if (hdr.streamId != 0) {
    return FailSession(ErrorCode::PROTOCOL_ERROR);
  }
  if ((payload.size() % 6) != 0) {
    return FailSession(ErrorCode::FRAME_SIZE_ERROR);
  }
  if (hdr.flags & kFlag_ACK) {
    if (!payload.empty()) {
      return FailSession(ErrorCode::FRAME_SIZE_ERROR);
    }
    mPeerSettingsAcked = true;
    mWaitingForPeerSettingsAck = false;
    return HttpStatus::Ok;
  }

  mReceivedPeerSettings = true;
  for (size_t i = 0; i < payload.size(); i += 6) {
    const uint8_t* p = reinterpret_cast<const uint8_t*>(payload.data() + i);
    uint16_t id = ReadUint16BE(p);
    uint32_t value = ReadUint32BE(p + 2);

    switch (id) {
      case SETTINGS_HEADER_TABLE_SIZE:
        mEncoder.SetAllowedTableSize(value);
        break;

      case SETTINGS_ENABLE_PUSH:
        if (value > 1) {
          return FailSession(ErrorCode::PROTOCOL_ERROR);
        }
        mPeerEnablePush = (value == 1);
        break;

      case SETTINGS_MAX_CONCURRENT_STREAMS:
        mPeerMaxConcurrentStreams = value;
        break;

      case SETTINGS_INITIAL_WINDOW_SIZE: {
        if (value > kMaxWindowSize) {
          return FailSession(ErrorCode::FLOW_CONTROL_ERROR);
        }
        int64_t delta = static_cast<int64_t>(value) - mPeerInitialWindow;
        mPeerInitialWindow = static_cast<int64_t>(value);
        for (auto& [sid, stream] : mStreams) {
          (void)sid;
          stream->AdjustSendWindow(delta);
          if (stream->SendWindow() > static_cast<int64_t>(kMaxWindowSize)) {
            return FailSession(ErrorCode::FLOW_CONTROL_ERROR);
          }
        }
        break;
      }

      case SETTINGS_MAX_FRAME_SIZE:
        if (value < kMaxFrameSizeLimit || value > kMaxAllowedFrameSize) {
          return FailSession(ErrorCode::PROTOCOL_ERROR);
        }
        mPeerMaxFrameSize = value;
        break;

      case SETTINGS_MAX_HEADER_LIST_SIZE:
        mPeerMaxHeaderListSize = value;
        break;

      default:
        // Неизвестные настройки должны игнорироваться (RFC 9113 §6.5).
        break;
    }
  }

  SendSettingsAck(outbound);
  return HttpStatus::Ok;
}

HttpStatus Http2Session::HandlePushPromiseFrame(const FrameHeader& hdr,
                                                std::string_view payload,
                                                std::string& outbound) {
  if (hdr.streamId == 0) {
    return FailSession(ErrorCode::PROTOCOL_ERROR);
  }
  if (mRole == Role::Client && !mPeerEnablePush) {
    return FailSession(ErrorCode::PROTOCOL_ERROR);
  }

  size_t pos = 0;
  size_t padLen = 0;
  if (hdr.flags & kFlag_PADDED) {
    if (payload.empty()) {
      return FailSession(ErrorCode::FRAME_SIZE_ERROR);
    }
    padLen = static_cast<uint8_t>(payload[0]);
    pos = 1;
  }
  if (payload.size() - pos < 4 + padLen) {
    return FailSession(ErrorCode::FRAME_SIZE_ERROR);
  }
  uint32_t promisedId =
      ReadUint32BE(reinterpret_cast<const uint8_t*>(payload.data() + pos)) &
      0x7fffffffU;
  pos += 4;

  if (mRole == Role::Client) {
    if ((promisedId & 1U) != 0 || promisedId <= mLastPeerStreamId) {
      return FailSession(ErrorCode::PROTOCOL_ERROR);
    }
    mLastPeerStreamId = promisedId;
    auto stream = std::make_unique<Http2Stream>(
        promisedId, mPeerInitialWindow, mLocalInitialWindow,
        Http2Stream::State::ReservedRemote);
    mStreams[promisedId] = std::move(stream);
  }

  std::string_view blockFragment = payload.substr(pos, payload.size() - pos - padLen);
  mHeaderBlockBuffer.assign(blockFragment);
  mPendingHeaderStreamId = promisedId;
  mPendingHeaderEndStream = false;
  mPendingHeaderIsPush = true;

  if (hdr.flags & kFlag_END_PUSH_PROMISE) {
    mExpectContinuationStreamId = 0;
    ProcessHeaderBlock(outbound);
  } else {
    mExpectContinuationStreamId = hdr.streamId;
  }
  return HttpStatus::Ok;
}

HttpStatus Http2Session::HandlePingFrame(const FrameHeader& hdr,
                                         std::string_view payload,
                                         std::string& outbound) {
  if (hdr.streamId != 0) {
    return FailSession(ErrorCode::PROTOCOL_ERROR);
  }
  if (payload.size() != 8) {
    return FailSession(ErrorCode::FRAME_SIZE_ERROR);
  }
  if (hdr.flags & kFlag_ACK) {
    ++mPingAckCount;
  } else {
    SendPing(payload, /*ack=*/true, outbound);
  }
  return HttpStatus::Ok;
}

HttpStatus Http2Session::HandleGoAwayFrame(const FrameHeader& hdr,
                                           std::string_view payload,
                                           std::string& outbound) {
  (void)outbound;
  if (hdr.streamId != 0) {
    return FailSession(ErrorCode::PROTOCOL_ERROR);
  }
  if (payload.size() < 8) {
    return FailSession(ErrorCode::FRAME_SIZE_ERROR);
  }
  const uint8_t* p = reinterpret_cast<const uint8_t*>(payload.data());
  mGoAwayId = ReadUint32BE(p) & 0x7fffffffU;
  uint32_t rawCode = ReadUint32BE(p + 4);
  mPeerGoAwayCode = static_cast<ErrorCode>(rawCode);
  mShouldGoAway = true;

  // Потоки с ID больше mGoAwayId не обрабатывались сервером (RFC 9113 §6.8).
  for (auto& [sid, stream] : mStreams) {
    if (sid > mGoAwayId && !stream->Closed()) {
      (void)stream->OnRecvRstStream(ErrorCode::REFUSED_STREAM_ERROR);
    }
  }
  return HttpStatus::Ok;
}

HttpStatus Http2Session::HandleWindowUpdateFrame(const FrameHeader& hdr,
                                                 std::string_view payload,
                                                 std::string& outbound) {
  if (payload.size() != 4) {
    return FailSession(ErrorCode::FRAME_SIZE_ERROR);
  }
  uint32_t increment =
      ReadUint32BE(reinterpret_cast<const uint8_t*>(payload.data())) & 0x7fffffffU;

  if (increment == 0) {
    if (hdr.streamId == 0) {
      return FailSession(ErrorCode::PROTOCOL_ERROR);
    }
    SendRstStream(hdr.streamId, ErrorCode::PROTOCOL_ERROR, outbound);
    return HttpStatus::Ok;
  }

  if (hdr.streamId == 0) {
    mConnSendWindow += static_cast<int64_t>(increment);
    if (mConnSendWindow > static_cast<int64_t>(kMaxWindowSize)) {
      return FailSession(ErrorCode::FLOW_CONTROL_ERROR);
    }
    return HttpStatus::Ok;
  }

  auto it = mStreams.find(hdr.streamId);
  if (it == mStreams.end()) {
    return HttpStatus::Ok;
  }
  Http2Stream* stream = it->second.get();
  if (stream->GetState() == Http2Stream::State::Idle) {
    return FailSession(ErrorCode::PROTOCOL_ERROR);
  }
  if (stream->Closed()) {
    return HttpStatus::Ok;
  }
  stream->UpdateSendWindow(static_cast<int64_t>(increment));
  if (stream->SendWindow() > static_cast<int64_t>(kMaxWindowSize)) {
    SendRstStream(hdr.streamId, ErrorCode::FLOW_CONTROL_ERROR, outbound);
    (void)stream->OnRecvRstStream(ErrorCode::FLOW_CONTROL_ERROR);
  }
  return HttpStatus::Ok;
}

}  // namespace network::http::http2
