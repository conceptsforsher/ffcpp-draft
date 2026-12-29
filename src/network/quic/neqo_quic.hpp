/* MPL 2.0 - network/quic
 *
 * Перевод на C++20 Rust-крейтов Mozilla Neqo (QUIC / HTTP/3):
 *   - third_party/rust/neqo-common/src/codec.rs    (QUIC varint RFC 9000 §16)
 *   - third_party/rust/neqo-transport/src/frame.rs (фреймы QUIC RFC 9000 §19)
 *   - third_party/rust/neqo-transport/src/packet/  (длинные и короткие заголовки)
 *   - third_party/rust/neqo-transport/src/rtt.rs   (оценка RTT RFC 9002 §5)
 *   - third_party/rust/neqo-transport/src/cc/      (контроль перегрузки NewReno RFC 9002 §7)
 *   - third_party/rust/neqo-http3/src/frames/      (фреймы HTTP/3 RFC 9114 §7)
 */
#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace network::quic {

// Максимальное 62-битное целое QUIC varint (RFC 9000 §16).
inline constexpr uint64_t kMaxVarint = (1ULL << 62) - 1ULL;

// Версии протокола QUIC (RFC 9000 / RFC 9369).
inline constexpr uint32_t kQuicVersion1 = 0x00000001U;
inline constexpr uint32_t kQuicVersion2 = 0x6b3343cfU;

//-----------------------------------------------------------------------------
// Переменные целые QUIC (RFC 9000 §16, neqo-common/src/codec.rs)
//-----------------------------------------------------------------------------
size_t VarintEncodedLength(uint64_t value) noexcept;
bool EncodeVarint(uint64_t value, std::vector<uint8_t>& out);
bool DecodeVarint(std::span<const uint8_t> data, size_t& offset,
                  uint64_t& out) noexcept;

//-----------------------------------------------------------------------------
// Заголовки пакетов QUIC (RFC 9000 §17)
//-----------------------------------------------------------------------------
enum class PacketType : uint8_t {
  VersionNegotiation = 0,
  Initial = 1,
  ZeroRtt = 2,
  Handshake = 3,
  Retry = 4,
  Short = 5,
};

struct PacketHeader {
  PacketType type{PacketType::Initial};
  uint32_t version{kQuicVersion1};
  std::vector<uint8_t> dcid;
  std::vector<uint8_t> scid;
  std::vector<uint8_t> token;   // Только для Initial
  uint64_t payloadLength{0};    // Для Long Header (кроме Retry/VN)
  uint8_t packetNumberLen{1};   // 1..4 байта
  uint32_t packetNumber{0};
  bool keyPhase{false};         // Только для Short Header
  bool spinBit{false};          // Только для Short Header
};

bool EncodePacketHeader(const PacketHeader& hdr, std::vector<uint8_t>& out);
std::optional<PacketHeader> DecodePacketHeader(std::span<const uint8_t> data,
                                               size_t& offset,
                                               size_t expectedShortDcidLen = 8);

//-----------------------------------------------------------------------------
// Фреймы QUIC (RFC 9000 §19, neqo-transport/src/frame.rs)
//-----------------------------------------------------------------------------
enum class FrameType : uint64_t {
  Padding = 0x00,
  Ping = 0x01,
  Ack = 0x02,
  AckEcn = 0x03,
  ResetStream = 0x04,
  StopSending = 0x05,
  Crypto = 0x06,
  NewToken = 0x07,
  StreamBase = 0x08,  // 0x08..0x0f (биты OFF=0x04, LEN=0x02, FIN=0x01)
  MaxData = 0x10,
  MaxStreamData = 0x11,
  MaxStreamsBiDi = 0x12,
  MaxStreamsUniDi = 0x13,
  NewConnectionId = 0x18,
  RetireConnectionId = 0x19,
  PathChallenge = 0x1a,
  PathResponse = 0x1b,
  ConnectionCloseTransport = 0x1c,
  ConnectionCloseApplication = 0x1d,
  HandshakeDone = 0x1e,
};

struct PaddingFrame {};
struct PingFrame {};

struct AckRange {
  uint64_t gap{0};
  uint64_t ackRangeLength{0};
};

struct AckFrame {
  uint64_t largestAcknowledged{0};
  uint64_t ackDelay{0};
  uint64_t firstAckRange{0};
  std::vector<AckRange> additionalRanges;
};

struct CryptoFrame {
  uint64_t offset{0};
  std::vector<uint8_t> data;
};

struct StreamFrame {
  uint64_t streamId{0};
  uint64_t offset{0};
  bool hasOffset{false};
  bool hasLength{true};
  bool fin{false};
  std::vector<uint8_t> data;
};

struct MaxDataFrame {
  uint64_t maximumData{0};
};

struct MaxStreamDataFrame {
  uint64_t streamId{0};
  uint64_t maximumStreamData{0};
};

struct NewConnectionIdFrame {
  uint64_t sequenceNumber{0};
  uint64_t retirePriorTo{0};
  std::vector<uint8_t> connectionId;
  uint8_t statelessResetToken[16]{};
};

struct ConnectionCloseFrame {
  bool isApplication{false};
  uint64_t errorCode{0};
  uint64_t triggerFrameType{0};  // Только для transport close
  std::string reasonPhrase;
};

struct HandshakeDoneFrame {};

using QuicFrame = std::variant<PaddingFrame, PingFrame, AckFrame, CryptoFrame,
                               StreamFrame, MaxDataFrame, MaxStreamDataFrame,
                               NewConnectionIdFrame, ConnectionCloseFrame,
                               HandshakeDoneFrame>;

bool EncodeQuicFrame(const QuicFrame& frame, std::vector<uint8_t>& out);
std::optional<QuicFrame> DecodeQuicFrame(std::span<const uint8_t> data,
                                         size_t& offset);

//-----------------------------------------------------------------------------
// Оценка RTT и контроль перегрузки NewReno (RFC 9002 §5 & §7)
//-----------------------------------------------------------------------------
class RttEstimator {
 public:
  explicit RttEstimator(uint64_t initialRttUs = 333000ULL,
                        uint64_t maxAckDelayUs = 25000ULL) noexcept;

  void Update(uint64_t latestRttUs, uint64_t ackDelayUs,
              bool handshakeConfirmed) noexcept;

  uint64_t LatestRttUs() const noexcept { return mLatestRttUs; }
  uint64_t MinRttUs() const noexcept { return mMinRttUs; }
  uint64_t SmoothedRttUs() const noexcept { return mSmoothedRttUs; }
  uint64_t RttVarUs() const noexcept { return mRttVarUs; }
  uint64_t PtoUs(bool includeMaxAckDelay = true) const noexcept;

 private:
  bool mHasSample{false};
  uint64_t mLatestRttUs;
  uint64_t mMinRttUs{0};
  uint64_t mSmoothedRttUs;
  uint64_t mRttVarUs;
  uint64_t mMaxAckDelayUs;
};

class NewRenoCongestionController {
 public:
  explicit NewRenoCongestionController(uint64_t maxDatagramSize = 1200) noexcept;

  void OnPacketSent(uint64_t bytes) noexcept;
  void OnPacketAcked(uint64_t bytes, uint64_t sentTimeUs,
                     bool appLimited = false) noexcept;
  void OnPacketsLost(uint64_t lostBytes, uint64_t largestLostSentTimeUs,
                     uint64_t nowUs) noexcept;
  void OnPersistentCongestion() noexcept;

  uint64_t CongestionWindow() const noexcept { return mCwnd; }
  uint64_t SlowStartThreshold() const noexcept { return mSsthresh; }
  uint64_t BytesInFlight() const noexcept { return mBytesInFlight; }
  bool InRecovery(uint64_t sentTimeUs) const noexcept {
    return mCongestionRecoveryStartUs != 0 &&
           sentTimeUs <= mCongestionRecoveryStartUs;
  }
  uint64_t AvailableWindow() const noexcept {
    return mCwnd > mBytesInFlight ? mCwnd - mBytesInFlight : 0;
  }

 private:
  uint64_t mMaxDatagramSize;
  uint64_t mMinimumWindow;
  uint64_t mCwnd;
  uint64_t mSsthresh;
  uint64_t mBytesInFlight{0};
  uint64_t mCongestionRecoveryStartUs{0};
};

//-----------------------------------------------------------------------------
// Фреймы HTTP/3 (RFC 9114 §7, neqo-http3/src/frames/hframe.rs)
//-----------------------------------------------------------------------------
enum class H3FrameType : uint64_t {
  Data = 0x00,
  Headers = 0x01,
  CancelPush = 0x03,
  Settings = 0x04,
  PushPromise = 0x05,
  Goaway = 0x07,
  MaxPushId = 0x0d,
};

enum class H3SettingId : uint64_t {
  QpackMaxTableCapacity = 0x01,
  MaxFieldSectionSize = 0x06,
  QpackBlockedStreams = 0x07,
  EnableConnectProtocol = 0x08,
  H3Datagram = 0x33,
};

struct H3Frame {
  uint64_t type{0};
  std::vector<uint8_t> payload;
  // Разобранные пары (id, value) для фрейма SETTINGS.
  std::vector<std::pair<uint64_t, uint64_t>> settings;
  // Идентификатор потока для GOAWAY / MAX_PUSH_ID / CANCEL_PUSH.
  uint64_t idValue{0};
};

bool EncodeH3DataFrame(std::span<const uint8_t> data, std::vector<uint8_t>& out);
bool EncodeH3HeadersFrame(std::span<const uint8_t> encodedFieldSection,
                          std::vector<uint8_t>& out);
bool EncodeH3SettingsFrame(
    const std::vector<std::pair<uint64_t, uint64_t>>& settings,
    std::vector<uint8_t>& out);
bool EncodeH3GoawayFrame(uint64_t streamId, std::vector<uint8_t>& out);
bool EncodeH3MaxPushIdFrame(uint64_t pushId, std::vector<uint8_t>& out);
std::optional<H3Frame> DecodeH3Frame(std::span<const uint8_t> data,
                                     size_t& offset);

}  // namespace network::quic
