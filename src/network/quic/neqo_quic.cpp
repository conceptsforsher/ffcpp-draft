/* MPL 2.0 - network/quic
 *
 * Реализация QUIC varint, заголовков пакетов, фреймов RFC 9000,
 * RTT/NewReno RFC 9002 и HTTP/3 фреймов RFC 9114 (перевод Mozilla Neqo).
 */
#include "network/quic/neqo_quic.hpp"

#include <algorithm>
#include <cstring>
#include <limits>

namespace network::quic {

namespace {

void WriteU32BE(std::vector<uint8_t>& out, uint32_t v) {
  out.push_back(static_cast<uint8_t>((v >> 24) & 0xFF));
  out.push_back(static_cast<uint8_t>((v >> 16) & 0xFF));
  out.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
  out.push_back(static_cast<uint8_t>(v & 0xFF));
}

uint32_t ReadU32BE(const uint8_t* p) noexcept {
  return (static_cast<uint32_t>(p[0]) << 24) |
         (static_cast<uint32_t>(p[1]) << 16) |
         (static_cast<uint32_t>(p[2]) << 8) |
         static_cast<uint32_t>(p[3]);
}

bool IsReservedH3FrameType(uint64_t t) noexcept {
  // RFC 9114 §7.2.8 / neqo-http3: H2-фреймы 0x2, 0x6, 0x8, 0x9 запрещены в H3.
  return t == 0x02 || t == 0x06 || t == 0x08 || t == 0x09;
}

}  // namespace

//-----------------------------------------------------------------------------
// QUIC Variable-Length Integers (RFC 9000 §16)
//-----------------------------------------------------------------------------

size_t VarintEncodedLength(uint64_t value) noexcept {
  if (value <= 63ULL) return 1;
  if (value <= 16383ULL) return 2;
  if (value <= 1073741823ULL) return 4;
  if (value <= kMaxVarint) return 8;
  return 0;
}

bool EncodeVarint(uint64_t value, std::vector<uint8_t>& out) {
  if (value > kMaxVarint) {
    return false;
  }
  if (value <= 63ULL) {
    out.push_back(static_cast<uint8_t>(value));
  } else if (value <= 16383ULL) {
    out.push_back(static_cast<uint8_t>(0x40U | ((value >> 8) & 0x3FU)));
    out.push_back(static_cast<uint8_t>(value & 0xFFU));
  } else if (value <= 1073741823ULL) {
    out.push_back(static_cast<uint8_t>(0x80U | ((value >> 24) & 0x3FU)));
    out.push_back(static_cast<uint8_t>((value >> 16) & 0xFFU));
    out.push_back(static_cast<uint8_t>((value >> 8) & 0xFFU));
    out.push_back(static_cast<uint8_t>(value & 0xFFU));
  } else {
    out.push_back(static_cast<uint8_t>(0xC0U | ((value >> 56) & 0x3FU)));
    out.push_back(static_cast<uint8_t>((value >> 48) & 0xFFU));
    out.push_back(static_cast<uint8_t>((value >> 40) & 0xFFU));
    out.push_back(static_cast<uint8_t>((value >> 32) & 0xFFU));
    out.push_back(static_cast<uint8_t>((value >> 24) & 0xFFU));
    out.push_back(static_cast<uint8_t>((value >> 16) & 0xFFU));
    out.push_back(static_cast<uint8_t>((value >> 8) & 0xFFU));
    out.push_back(static_cast<uint8_t>(value & 0xFFU));
  }
  return true;
}

bool DecodeVarint(std::span<const uint8_t> data, size_t& offset,
                  uint64_t& out) noexcept {
  if (offset >= data.size()) {
    return false;
  }
  uint8_t first = data[offset];
  uint8_t prefix = static_cast<uint8_t>(first >> 6);
  size_t len = size_t{1} << prefix;
  if (offset + len > data.size()) {
    return false;
  }
  uint64_t val = static_cast<uint64_t>(first & 0x3FU);
  for (size_t i = 1; i < len; ++i) {
    val = (val << 8) | static_cast<uint64_t>(data[offset + i]);
  }
  offset += len;
  out = val;
  return true;
}

//-----------------------------------------------------------------------------
// Заголовки пакетов QUIC (RFC 9000 §17)
//-----------------------------------------------------------------------------

bool EncodePacketHeader(const PacketHeader& hdr, std::vector<uint8_t>& out) {
  if (hdr.dcid.size() > 20 || hdr.scid.size() > 20) {
    return false;
  }
  if (hdr.type == PacketType::Short) {
    if (hdr.packetNumberLen < 1 || hdr.packetNumberLen > 4) return false;
    uint8_t b0 = static_cast<uint8_t>(0x40U |  // Fixed Bit = 1
                                      (hdr.spinBit ? 0x20U : 0U) |
                                      (hdr.keyPhase ? 0x04U : 0U) |
                                      ((hdr.packetNumberLen - 1U) & 0x03U));
    out.push_back(b0);
    out.insert(out.end(), hdr.dcid.begin(), hdr.dcid.end());
    for (uint8_t i = hdr.packetNumberLen; i > 0; --i) {
      out.push_back(static_cast<uint8_t>((hdr.packetNumber >> ((i - 1) * 8)) & 0xFFU));
    }
    return true;
  }

  // Long Header (RFC 9000 §17.2).
  uint8_t typeBits = 0;
  switch (hdr.type) {
    case PacketType::Initial:
      typeBits = 0;
      break;
    case PacketType::ZeroRtt:
      typeBits = 1;
      break;
    case PacketType::Handshake:
      typeBits = 2;
      break;
    case PacketType::Retry:
      typeBits = 3;
      break;
    case PacketType::VersionNegotiation:
      typeBits = 0;
      break;
    case PacketType::Short:
      return false;
  }

  uint8_t pnBits = 0;
  if (hdr.type != PacketType::Retry &&
      hdr.type != PacketType::VersionNegotiation) {
    if (hdr.packetNumberLen < 1 || hdr.packetNumberLen > 4) return false;
    pnBits = static_cast<uint8_t>((hdr.packetNumberLen - 1U) & 0x03U);
  }

  uint8_t b0 = static_cast<uint8_t>(0xC0U | (typeBits << 4) | pnBits);
  out.push_back(b0);
  WriteU32BE(out, hdr.type == PacketType::VersionNegotiation ? 0U : hdr.version);
  out.push_back(static_cast<uint8_t>(hdr.dcid.size()));
  out.insert(out.end(), hdr.dcid.begin(), hdr.dcid.end());
  out.push_back(static_cast<uint8_t>(hdr.scid.size()));
  out.insert(out.end(), hdr.scid.begin(), hdr.scid.end());

  if (hdr.type == PacketType::VersionNegotiation ||
      hdr.type == PacketType::Retry) {
    return true;
  }

  if (hdr.type == PacketType::Initial) {
    if (!EncodeVarint(hdr.token.size(), out)) return false;
    out.insert(out.end(), hdr.token.begin(), hdr.token.end());
  }

  if (!EncodeVarint(hdr.payloadLength, out)) return false;
  for (uint8_t i = hdr.packetNumberLen; i > 0; --i) {
    out.push_back(static_cast<uint8_t>((hdr.packetNumber >> ((i - 1) * 8)) & 0xFFU));
  }
  return true;
}

std::optional<PacketHeader> DecodePacketHeader(std::span<const uint8_t> data,
                                               size_t& offset,
                                               size_t expectedShortDcidLen) {
  if (offset >= data.size()) {
    return std::nullopt;
  }
  uint8_t b0 = data[offset++];
  PacketHeader hdr;

  if ((b0 & 0x80U) == 0) {
    // Short Header (1-RTT).
    if ((b0 & 0x40U) == 0) {
      return std::nullopt;  // Fixed Bit обязан быть равен 1
    }
    hdr.type = PacketType::Short;
    hdr.spinBit = (b0 & 0x20U) != 0;
    hdr.keyPhase = (b0 & 0x04U) != 0;
    hdr.packetNumberLen = static_cast<uint8_t>((b0 & 0x03U) + 1U);
    if (offset + expectedShortDcidLen + hdr.packetNumberLen > data.size()) {
      return std::nullopt;
    }
    hdr.dcid.assign(data.begin() + static_cast<ptrdiff_t>(offset),
                    data.begin() + static_cast<ptrdiff_t>(offset + expectedShortDcidLen));
    offset += expectedShortDcidLen;
    uint32_t pn = 0;
    for (uint8_t i = 0; i < hdr.packetNumberLen; ++i) {
      pn = (pn << 8) | data[offset++];
    }
    hdr.packetNumber = pn;
    return hdr;
  }

  // Long Header.
  if (offset + 5 > data.size()) {
    return std::nullopt;
  }
  hdr.version = ReadU32BE(data.data() + offset);
  offset += 4;

  uint8_t dcidLen = data[offset++];
  if (offset + dcidLen + 1 > data.size()) {
    return std::nullopt;
  }
  hdr.dcid.assign(data.begin() + static_cast<ptrdiff_t>(offset),
                  data.begin() + static_cast<ptrdiff_t>(offset + dcidLen));
  offset += dcidLen;

  uint8_t scidLen = data[offset++];
  if (offset + scidLen > data.size()) {
    return std::nullopt;
  }
  hdr.scid.assign(data.begin() + static_cast<ptrdiff_t>(offset),
                  data.begin() + static_cast<ptrdiff_t>(offset + scidLen));
  offset += scidLen;

  if (hdr.version == 0) {
    hdr.type = PacketType::VersionNegotiation;
    return hdr;
  }

  if ((b0 & 0x40U) == 0) {
    return std::nullopt;  // Fixed bit
  }
  uint8_t typeBits = static_cast<uint8_t>((b0 >> 4) & 0x03U);
  switch (typeBits) {
    case 0:
      hdr.type = PacketType::Initial;
      break;
    case 1:
      hdr.type = PacketType::ZeroRtt;
      break;
    case 2:
      hdr.type = PacketType::Handshake;
      break;
    case 3:
      hdr.type = PacketType::Retry;
      return hdr;
    default:
      return std::nullopt;
  }

  if (hdr.type == PacketType::Initial) {
    uint64_t tokLen = 0;
    if (!DecodeVarint(data, offset, tokLen) || offset + tokLen > data.size()) {
      return std::nullopt;
    }
    hdr.token.assign(data.begin() + static_cast<ptrdiff_t>(offset),
                     data.begin() + static_cast<ptrdiff_t>(offset + tokLen));
    offset += static_cast<size_t>(tokLen);
  }

  if (!DecodeVarint(data, offset, hdr.payloadLength)) {
    return std::nullopt;
  }
  hdr.packetNumberLen = static_cast<uint8_t>((b0 & 0x03U) + 1U);
  if (offset + hdr.packetNumberLen > data.size()) {
    return std::nullopt;
  }
  uint32_t pn = 0;
  for (uint8_t i = 0; i < hdr.packetNumberLen; ++i) {
    pn = (pn << 8) | data[offset++];
  }
  hdr.packetNumber = pn;
  return hdr;
}

//-----------------------------------------------------------------------------
// Фреймы QUIC (RFC 9000 §19)
//-----------------------------------------------------------------------------

bool EncodeQuicFrame(const QuicFrame& frame, std::vector<uint8_t>& out) {
  return std::visit(
      [&](const auto& f) -> bool {
        using T = std::decay_t<decltype(f)>;
        if constexpr (std::is_same_v<T, PaddingFrame>) {
          out.push_back(0x00);
          return true;
        } else if constexpr (std::is_same_v<T, PingFrame>) {
          out.push_back(0x01);
          return true;
        } else if constexpr (std::is_same_v<T, AckFrame>) {
          if (!EncodeVarint(static_cast<uint64_t>(FrameType::Ack), out)) return false;
          if (!EncodeVarint(f.largestAcknowledged, out)) return false;
          if (!EncodeVarint(f.ackDelay, out)) return false;
          if (!EncodeVarint(f.additionalRanges.size(), out)) return false;
          if (!EncodeVarint(f.firstAckRange, out)) return false;
          for (const auto& r : f.additionalRanges) {
            if (!EncodeVarint(r.gap, out)) return false;
            if (!EncodeVarint(r.ackRangeLength, out)) return false;
          }
          return true;
        } else if constexpr (std::is_same_v<T, CryptoFrame>) {
          if (!EncodeVarint(static_cast<uint64_t>(FrameType::Crypto), out)) return false;
          if (!EncodeVarint(f.offset, out)) return false;
          if (!EncodeVarint(f.data.size(), out)) return false;
          out.insert(out.end(), f.data.begin(), f.data.end());
          return true;
        } else if constexpr (std::is_same_v<T, StreamFrame>) {
          uint64_t type = static_cast<uint64_t>(FrameType::StreamBase);
          if (f.hasOffset || f.offset > 0) type |= 0x04U;
          if (f.hasLength) type |= 0x02U;
          if (f.fin) type |= 0x01U;
          if (!EncodeVarint(type, out)) return false;
          if (!EncodeVarint(f.streamId, out)) return false;
          if (type & 0x04U) {
            if (!EncodeVarint(f.offset, out)) return false;
          }
          if (type & 0x02U) {
            if (!EncodeVarint(f.data.size(), out)) return false;
          }
          out.insert(out.end(), f.data.begin(), f.data.end());
          return true;
        } else if constexpr (std::is_same_v<T, MaxDataFrame>) {
          if (!EncodeVarint(static_cast<uint64_t>(FrameType::MaxData), out)) return false;
          return EncodeVarint(f.maximumData, out);
        } else if constexpr (std::is_same_v<T, MaxStreamDataFrame>) {
          if (!EncodeVarint(static_cast<uint64_t>(FrameType::MaxStreamData), out)) return false;
          if (!EncodeVarint(f.streamId, out)) return false;
          return EncodeVarint(f.maximumStreamData, out);
        } else if constexpr (std::is_same_v<T, NewConnectionIdFrame>) {
          if (f.connectionId.empty() || f.connectionId.size() > 20) return false;
          if (!EncodeVarint(static_cast<uint64_t>(FrameType::NewConnectionId), out)) return false;
          if (!EncodeVarint(f.sequenceNumber, out)) return false;
          if (!EncodeVarint(f.retirePriorTo, out)) return false;
          out.push_back(static_cast<uint8_t>(f.connectionId.size()));
          out.insert(out.end(), f.connectionId.begin(), f.connectionId.end());
          out.insert(out.end(), f.statelessResetToken, f.statelessResetToken + 16);
          return true;
        } else if constexpr (std::is_same_v<T, ConnectionCloseFrame>) {
          uint64_t t = f.isApplication
                           ? static_cast<uint64_t>(FrameType::ConnectionCloseApplication)
                           : static_cast<uint64_t>(FrameType::ConnectionCloseTransport);
          if (!EncodeVarint(t, out)) return false;
          if (!EncodeVarint(f.errorCode, out)) return false;
          if (!f.isApplication) {
            if (!EncodeVarint(f.triggerFrameType, out)) return false;
          }
          if (!EncodeVarint(f.reasonPhrase.size(), out)) return false;
          out.insert(out.end(), f.reasonPhrase.begin(), f.reasonPhrase.end());
          return true;
        } else if constexpr (std::is_same_v<T, HandshakeDoneFrame>) {
          return EncodeVarint(static_cast<uint64_t>(FrameType::HandshakeDone), out);
        }
      },
      frame);
}

std::optional<QuicFrame> DecodeQuicFrame(std::span<const uint8_t> data,
                                         size_t& offset) {
  uint64_t frameType = 0;
  if (!DecodeVarint(data, offset, frameType)) {
    return std::nullopt;
  }

  if (frameType == static_cast<uint64_t>(FrameType::Padding)) {
    return PaddingFrame{};
  }
  if (frameType == static_cast<uint64_t>(FrameType::Ping)) {
    return PingFrame{};
  }
  if (frameType == static_cast<uint64_t>(FrameType::HandshakeDone)) {
    return HandshakeDoneFrame{};
  }
  if (frameType == static_cast<uint64_t>(FrameType::Ack)) {
    AckFrame ack;
    uint64_t rangeCount = 0;
    if (!DecodeVarint(data, offset, ack.largestAcknowledged) ||
        !DecodeVarint(data, offset, ack.ackDelay) ||
        !DecodeVarint(data, offset, rangeCount) ||
        !DecodeVarint(data, offset, ack.firstAckRange)) {
      return std::nullopt;
    }
    if (rangeCount > 1024) return std::nullopt;
    ack.additionalRanges.reserve(static_cast<size_t>(rangeCount));
    for (uint64_t i = 0; i < rangeCount; ++i) {
      AckRange r;
      if (!DecodeVarint(data, offset, r.gap) ||
          !DecodeVarint(data, offset, r.ackRangeLength)) {
        return std::nullopt;
      }
      ack.additionalRanges.push_back(r);
    }
    return ack;
  }
  if (frameType == static_cast<uint64_t>(FrameType::Crypto)) {
    CryptoFrame cf;
    uint64_t len = 0;
    if (!DecodeVarint(data, offset, cf.offset) ||
        !DecodeVarint(data, offset, len) || offset + len > data.size()) {
      return std::nullopt;
    }
    cf.data.assign(data.begin() + static_cast<ptrdiff_t>(offset),
                   data.begin() + static_cast<ptrdiff_t>(offset + len));
    offset += static_cast<size_t>(len);
    return cf;
  }
  if (frameType >= 0x08ULL && frameType <= 0x0FULL) {
    StreamFrame sf;
    sf.hasOffset = (frameType & 0x04ULL) != 0;
    sf.hasLength = (frameType & 0x02ULL) != 0;
    sf.fin = (frameType & 0x01ULL) != 0;
    if (!DecodeVarint(data, offset, sf.streamId)) return std::nullopt;
    if (sf.hasOffset && !DecodeVarint(data, offset, sf.offset)) return std::nullopt;
    size_t len = 0;
    if (sf.hasLength) {
      uint64_t parsedLen = 0;
      if (!DecodeVarint(data, offset, parsedLen) ||
          offset + parsedLen > data.size()) {
        return std::nullopt;
      }
      len = static_cast<size_t>(parsedLen);
    } else {
      len = data.size() - offset;
    }
    sf.data.assign(data.begin() + static_cast<ptrdiff_t>(offset),
                   data.begin() + static_cast<ptrdiff_t>(offset + len));
    offset += len;
    return sf;
  }
  if (frameType == static_cast<uint64_t>(FrameType::MaxData)) {
    MaxDataFrame mf;
    if (!DecodeVarint(data, offset, mf.maximumData)) return std::nullopt;
    return mf;
  }
  if (frameType == static_cast<uint64_t>(FrameType::MaxStreamData)) {
    MaxStreamDataFrame msf;
    if (!DecodeVarint(data, offset, msf.streamId) ||
        !DecodeVarint(data, offset, msf.maximumStreamData)) {
      return std::nullopt;
    }
    return msf;
  }
  if (frameType == static_cast<uint64_t>(FrameType::NewConnectionId)) {
    NewConnectionIdFrame ncid;
    if (!DecodeVarint(data, offset, ncid.sequenceNumber) ||
        !DecodeVarint(data, offset, ncid.retirePriorTo) ||
        offset >= data.size()) {
      return std::nullopt;
    }
    uint8_t len = data[offset++];
    if (len < 1 || len > 20 || offset + len + 16 > data.size()) {
      return std::nullopt;
    }
    ncid.connectionId.assign(data.begin() + static_cast<ptrdiff_t>(offset),
                             data.begin() + static_cast<ptrdiff_t>(offset + len));
    offset += len;
    std::memcpy(ncid.statelessResetToken, data.data() + offset, 16);
    offset += 16;
    return ncid;
  }
  if (frameType == static_cast<uint64_t>(FrameType::ConnectionCloseTransport) ||
      frameType == static_cast<uint64_t>(FrameType::ConnectionCloseApplication)) {
    ConnectionCloseFrame cc;
    cc.isApplication =
        (frameType == static_cast<uint64_t>(FrameType::ConnectionCloseApplication));
    if (!DecodeVarint(data, offset, cc.errorCode)) return std::nullopt;
    if (!cc.isApplication && !DecodeVarint(data, offset, cc.triggerFrameType)) {
      return std::nullopt;
    }
    uint64_t reasonLen = 0;
    if (!DecodeVarint(data, offset, reasonLen) ||
        offset + reasonLen > data.size()) {
      return std::nullopt;
    }
    cc.reasonPhrase.assign(
        reinterpret_cast<const char*>(data.data() + offset),
        static_cast<size_t>(reasonLen));
    offset += static_cast<size_t>(reasonLen);
    return cc;
  }
  return std::nullopt;
}

//-----------------------------------------------------------------------------
// RFC 9002 §5 RTT Estimator
//-----------------------------------------------------------------------------

RttEstimator::RttEstimator(uint64_t initialRttUs,
                           uint64_t maxAckDelayUs) noexcept
    : mLatestRttUs(initialRttUs),
      mSmoothedRttUs(initialRttUs),
      mRttVarUs(initialRttUs / 2),
      mMaxAckDelayUs(maxAckDelayUs) {}

void RttEstimator::Update(uint64_t latestRttUs, uint64_t ackDelayUs,
                          bool handshakeConfirmed) noexcept {
  mLatestRttUs = latestRttUs;
  if (!mHasSample) {
    mHasSample = true;
    mMinRttUs = latestRttUs;
    mSmoothedRttUs = latestRttUs;
    mRttVarUs = latestRttUs / 2;
    return;
  }

  mMinRttUs = std::min(mMinRttUs, latestRttUs);
  uint64_t effectiveAckDelay = ackDelayUs;
  if (handshakeConfirmed) {
    effectiveAckDelay = std::min(effectiveAckDelay, mMaxAckDelayUs);
  }
  uint64_t adjustedRtt = latestRttUs;
  if (latestRttUs >= mMinRttUs + effectiveAckDelay) {
    adjustedRtt = latestRttUs - effectiveAckDelay;
  }

  uint64_t diff = (mSmoothedRttUs > adjustedRtt)
                      ? (mSmoothedRttUs - adjustedRtt)
                      : (adjustedRtt - mSmoothedRttUs);
  mRttVarUs = (3 * mRttVarUs + diff) / 4;
  mSmoothedRttUs = (7 * mSmoothedRttUs + adjustedRtt) / 8;
}

uint64_t RttEstimator::PtoUs(bool includeMaxAckDelay) const noexcept {
  constexpr uint64_t kGranularityUs = 1000ULL;
  return mSmoothedRttUs + std::max(4 * mRttVarUs, kGranularityUs) +
         (includeMaxAckDelay ? mMaxAckDelayUs : 0ULL);
}

//-----------------------------------------------------------------------------
// RFC 9002 §7 NewReno Congestion Controller
//-----------------------------------------------------------------------------

NewRenoCongestionController::NewRenoCongestionController(
    uint64_t maxDatagramSize) noexcept
    : mMaxDatagramSize(maxDatagramSize),
      mMinimumWindow(2 * maxDatagramSize),
      mCwnd(std::min<uint64_t>(10 * maxDatagramSize,
                               std::max<uint64_t>(14720, 2 * maxDatagramSize))),
      mSsthresh(std::numeric_limits<uint64_t>::max()) {}

void NewRenoCongestionController::OnPacketSent(uint64_t bytes) noexcept {
  mBytesInFlight += bytes;
}

void NewRenoCongestionController::OnPacketAcked(uint64_t bytes,
                                                uint64_t sentTimeUs,
                                                bool appLimited) noexcept {
  mBytesInFlight = (mBytesInFlight >= bytes) ? (mBytesInFlight - bytes) : 0;
  if (appLimited || InRecovery(sentTimeUs)) {
    return;
  }
  if (mCwnd < mSsthresh) {
    // Slow Start.
    mCwnd += bytes;
  } else {
    // Congestion Avoidance (аддитивное увеличение ~1 MSS за RTT).
    mCwnd += std::max<uint64_t>(1, (mMaxDatagramSize * bytes) / mCwnd);
  }
}

void NewRenoCongestionController::OnPacketsLost(uint64_t lostBytes,
                                                uint64_t largestLostSentTimeUs,
                                                uint64_t nowUs) noexcept {
  mBytesInFlight =
      (mBytesInFlight >= lostBytes) ? (mBytesInFlight - lostBytes) : 0;
  if (InRecovery(largestLostSentTimeUs)) {
    return;
  }
  mCongestionRecoveryStartUs = nowUs;
  mSsthresh = std::max(mCwnd / 2, mMinimumWindow);
  mCwnd = mSsthresh;
}

void NewRenoCongestionController::OnPersistentCongestion() noexcept {
  mCwnd = mMinimumWindow;
  mCongestionRecoveryStartUs = 0;
}

//-----------------------------------------------------------------------------
// HTTP/3 Framing (RFC 9114 §7)
//-----------------------------------------------------------------------------

bool EncodeH3DataFrame(std::span<const uint8_t> data,
                       std::vector<uint8_t>& out) {
  if (!EncodeVarint(static_cast<uint64_t>(H3FrameType::Data), out)) return false;
  if (!EncodeVarint(data.size(), out)) return false;
  out.insert(out.end(), data.begin(), data.end());
  return true;
}

bool EncodeH3HeadersFrame(std::span<const uint8_t> encodedFieldSection,
                          std::vector<uint8_t>& out) {
  if (!EncodeVarint(static_cast<uint64_t>(H3FrameType::Headers), out)) return false;
  if (!EncodeVarint(encodedFieldSection.size(), out)) return false;
  out.insert(out.end(), encodedFieldSection.begin(), encodedFieldSection.end());
  return true;
}

bool EncodeH3SettingsFrame(
    const std::vector<std::pair<uint64_t, uint64_t>>& settings,
    std::vector<uint8_t>& out) {
  std::vector<uint8_t> body;
  for (const auto& [id, val] : settings) {
    if (!EncodeVarint(id, body) || !EncodeVarint(val, body)) return false;
  }
  if (!EncodeVarint(static_cast<uint64_t>(H3FrameType::Settings), out)) return false;
  if (!EncodeVarint(body.size(), out)) return false;
  out.insert(out.end(), body.begin(), body.end());
  return true;
}

bool EncodeH3GoawayFrame(uint64_t streamId, std::vector<uint8_t>& out) {
  std::vector<uint8_t> body;
  if (!EncodeVarint(streamId, body)) return false;
  if (!EncodeVarint(static_cast<uint64_t>(H3FrameType::Goaway), out)) return false;
  if (!EncodeVarint(body.size(), out)) return false;
  out.insert(out.end(), body.begin(), body.end());
  return true;
}

bool EncodeH3MaxPushIdFrame(uint64_t pushId, std::vector<uint8_t>& out) {
  std::vector<uint8_t> body;
  if (!EncodeVarint(pushId, body)) return false;
  if (!EncodeVarint(static_cast<uint64_t>(H3FrameType::MaxPushId), out)) return false;
  if (!EncodeVarint(body.size(), out)) return false;
  out.insert(out.end(), body.begin(), body.end());
  return true;
}

std::optional<H3Frame> DecodeH3Frame(std::span<const uint8_t> data,
                                     size_t& offset) {
  uint64_t type = 0;
  uint64_t len = 0;
  if (!DecodeVarint(data, offset, type) || !DecodeVarint(data, offset, len)) {
    return std::nullopt;
  }
  if (IsReservedH3FrameType(type)) {
    return std::nullopt;
  }
  if (offset + len > data.size()) {
    return std::nullopt;
  }

  H3Frame frame;
  frame.type = type;
  std::span<const uint8_t> body(data.data() + offset, static_cast<size_t>(len));
  frame.payload.assign(body.begin(), body.end());
  offset += static_cast<size_t>(len);

  if (type == static_cast<uint64_t>(H3FrameType::Settings)) {
    size_t pos = 0;
    while (pos < body.size()) {
      uint64_t id = 0;
      uint64_t val = 0;
      if (!DecodeVarint(body, pos, id) || !DecodeVarint(body, pos, val)) {
        return std::nullopt;
      }
      // Запрещённые HTTP/2 настройки в HTTP/3 (RFC 9114 §7.2.4.1).
      if (id == 0x02 || id == 0x03 || id == 0x04 || id == 0x05) {
        return std::nullopt;
      }
      frame.settings.emplace_back(id, val);
    }
  } else if (type == static_cast<uint64_t>(H3FrameType::Goaway) ||
             type == static_cast<uint64_t>(H3FrameType::MaxPushId) ||
             type == static_cast<uint64_t>(H3FrameType::CancelPush)) {
    size_t pos = 0;
    if (!DecodeVarint(body, pos, frame.idValue) || pos != body.size()) {
      return std::nullopt;
    }
  }

  return frame;
}

}  // namespace network::quic
