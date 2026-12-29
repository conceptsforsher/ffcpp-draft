/* MPL 2.0 - media/containers
 *
 * Реализация демультиплексоров медиаконтейнеров Mozilla Firefox:
 *   1. ISO BMFF / MP4 + Fragmented MP4 (fMP4) для HTML5 <video> и MSE
 *      (аналог dom/media/mp4/Box.cpp, MoofParser.cpp, MP4Metadata.cpp):
 *      ftyp, moov, mvhd, trak, tkhd, mdia, mdhd, hdlr, minf, stbl, stsd,
 *      stts, stsz, stco, moof, mfhd, traf, tfhd, tfdt, trun, mdat.
 *   2. Ogg (RFC 3533 с CRC-32 полиномом 0x04C11DB7, OpusHead / Vorbis)
 *   3. FLAC (fLaC + STREAMINFO 34-byte metadata block)
 */
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace media {

//-----------------------------------------------------------------------------
// 1. ISO BMFF / MP4 & Fragmented MP4 (fMP4) Demuxer
//-----------------------------------------------------------------------------

struct Mp4TrackInfo {
  uint32_t trackId{0};
  std::string handlerType;   // "vide" | "soun" | ...
  std::string codecFourCC;   // "avc1" | "hev1" | "av01" | "vp09" | "mp4a" | "Opus"
  uint32_t timescale{0};
  uint64_t durationUnits{0};
  double durationSeconds() const noexcept {
    return timescale > 0 ? static_cast<double>(durationUnits) / static_cast<double>(timescale) : 0.0;
  }
  uint32_t width{0};
  uint32_t height{0};
  uint32_t sampleCount{0};
};

struct Mp4FragmentInfo {
  uint32_t sequenceNumber{0};
  uint32_t trackId{0};
  uint64_t baseMediaDecodeTime{0};
  uint32_t sampleCount{0};
  uint64_t totalSampleDuration{0};
  size_t mdatPayloadBytes{0};
};

struct Mp4Metadata {
  std::string majorBrand;
  uint32_t minorVersion{0};
  std::vector<std::string> compatibleBrands;
  uint32_t movieTimescale{0};
  uint64_t movieDurationUnits{0};
  double durationSeconds() const noexcept {
    return movieTimescale > 0
               ? static_cast<double>(movieDurationUnits) / static_cast<double>(movieTimescale)
               : 0.0;
  }
  std::vector<Mp4TrackInfo> tracks;
  std::vector<Mp4FragmentInfo> fragments;
  size_t totalMdatBytes{0};
  bool hasFtyp{false};
  bool hasMoov{false};
  bool isFragmented{false};
};

std::optional<Mp4Metadata> ParseMp4Container(const uint8_t* data, size_t size);
std::optional<Mp4Metadata> ParseMp4Container(const std::vector<uint8_t>& bytes);

// Вспомогательные строители валидных MP4 / fMP4 сегментов (ISO/IEC 14496-12)
// для генерации медиасегментов и интеграционного тестирования MSE.
std::vector<uint8_t> BuildMinimalMp4(uint32_t width, uint32_t height,
                                     uint32_t timescale, uint32_t durationUnits,
                                     std::string_view videoCodecFourCC = "avc1",
                                     const std::vector<uint8_t>& mdatPayload = {});

std::vector<uint8_t> BuildMinimalFmp4Segment(uint32_t seqNum, uint32_t trackId,
                                             uint64_t baseDecodeTime,
                                             uint32_t sampleCount,
                                             uint32_t defaultSampleDuration,
                                             const std::vector<uint8_t>& mdatPayload);

//-----------------------------------------------------------------------------
// 2. Ogg (RFC 3533) — Opus / Vorbis Demuxer
//-----------------------------------------------------------------------------

struct OggPageInfo {
  uint8_t headerType{0};  // 0x01=cont, 0x02=BOS, 0x04=EOS
  uint64_t granulePosition{0};
  uint32_t serialNumber{0};
  uint32_t pageSequence{0};
  bool crcValid{false};
  std::vector<uint8_t> payload;
};

struct OggContainerInfo {
  std::vector<OggPageInfo> pages;
  std::string codec;        // "opus" | "vorbis" | "unknown"
  uint32_t sampleRate{0};
  uint8_t channels{0};
  uint16_t opusPreSkip{0};
  bool allCrcValid{true};
};

uint32_t ComputeOggCrc32(const uint8_t* data, size_t len) noexcept;
std::optional<OggContainerInfo> ParseOggContainer(const uint8_t* data, size_t size);
std::optional<OggContainerInfo> ParseOggContainer(const std::vector<uint8_t>& bytes);
std::vector<uint8_t> BuildOggOpusPage(uint32_t serial, uint32_t seq, uint8_t flags,
                                      uint64_t granule,
                                      const std::vector<uint8_t>& payload);

//-----------------------------------------------------------------------------
// 3. FLAC (Free Lossless Audio Codec) StreamInfo Demuxer
//-----------------------------------------------------------------------------

struct FlacStreamInfo {
  uint16_t minBlockSize{0};
  uint16_t maxBlockSize{0};
  uint32_t minFrameSize{0};
  uint32_t maxFrameSize{0};
  uint32_t sampleRate{0};
  uint8_t channels{0};
  uint8_t bitsPerSample{0};
  uint64_t totalSamples{0};
  double durationSeconds() const noexcept {
    return sampleRate > 0 ? static_cast<double>(totalSamples) / static_cast<double>(sampleRate) : 0.0;
  }
};

std::optional<FlacStreamInfo> ParseFlacHeader(const uint8_t* data, size_t size);
std::optional<FlacStreamInfo> ParseFlacHeader(const std::vector<uint8_t>& bytes);
std::vector<uint8_t> BuildMinimalFlacHeader(uint32_t sampleRate, uint8_t channels,
                                            uint8_t bitsPerSample,
                                            uint64_t totalSamples);

}  // namespace media
