/* MPL 2.0 - media/containers
 *
 * Реализация ISO BMFF / MP4 / fMP4, Ogg (RFC 3533 CRC-32 + Opus/Vorbis)
 * и FLAC STREAMINFO демультиплексоров.
 */
#include "media/containers.hpp"

#include <algorithm>
#include <cstring>

namespace media {

namespace {

uint16_t ReadBe16(const uint8_t* p) noexcept {
  return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8) | p[1]);
}

uint32_t ReadBe32(const uint8_t* p) noexcept {
  return (static_cast<uint32_t>(p[0]) << 24) |
         (static_cast<uint32_t>(p[1]) << 16) |
         (static_cast<uint32_t>(p[2]) << 8) |
         static_cast<uint32_t>(p[3]);
}

uint64_t ReadBe64(const uint8_t* p) noexcept {
  return (static_cast<uint64_t>(ReadBe32(p)) << 32) | ReadBe32(p + 4);
}

uint32_t ReadLe32(const uint8_t* p) noexcept {
  return static_cast<uint32_t>(p[0]) |
         (static_cast<uint32_t>(p[1]) << 8) |
         (static_cast<uint32_t>(p[2]) << 16) |
         (static_cast<uint32_t>(p[3]) << 24);
}

uint64_t ReadLe64(const uint8_t* p) noexcept {
  return static_cast<uint64_t>(ReadLe32(p)) |
         (static_cast<uint64_t>(ReadLe32(p + 4)) << 32);
}

void WriteBe16(std::vector<uint8_t>& out, uint16_t v) {
  out.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
  out.push_back(static_cast<uint8_t>(v & 0xFF));
}

void WriteBe32(std::vector<uint8_t>& out, uint32_t v) {
  out.push_back(static_cast<uint8_t>((v >> 24) & 0xFF));
  out.push_back(static_cast<uint8_t>((v >> 16) & 0xFF));
  out.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
  out.push_back(static_cast<uint8_t>(v & 0xFF));
}

void WriteLe32(std::vector<uint8_t>& out, uint32_t v) {
  out.push_back(static_cast<uint8_t>(v & 0xFF));
  out.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
  out.push_back(static_cast<uint8_t>((v >> 16) & 0xFF));
  out.push_back(static_cast<uint8_t>((v >> 24) & 0xFF));
}

void WriteLe64(std::vector<uint8_t>& out, uint64_t v) {
  WriteLe32(out, static_cast<uint32_t>(v & 0xFFFFFFFFULL));
  WriteLe32(out, static_cast<uint32_t>((v >> 32) & 0xFFFFFFFFULL));
}

std::string FourCC(const uint8_t* p) {
  return std::string(reinterpret_cast<const char*>(p), 4);
}

std::vector<uint8_t> WrapMp4Box(std::string_view type,
                                const std::vector<uint8_t>& payload) {
  std::vector<uint8_t> box;
  uint32_t total = static_cast<uint32_t>(8 + payload.size());
  WriteBe32(box, total);
  for (size_t i = 0; i < 4; ++i) {
    box.push_back(i < type.size() ? static_cast<uint8_t>(type[i]) : static_cast<uint8_t>(' '));
  }
  box.insert(box.end(), payload.begin(), payload.end());
  return box;
}

void ParseMp4Boxes(const uint8_t* data, size_t size, int depth,
                   Mp4Metadata& meta, Mp4TrackInfo* curTrack,
                   Mp4FragmentInfo* curFrag) {
  if (depth > 16) return;
  size_t off = 0;
  while (off + 8 <= size) {
    uint64_t boxSize = ReadBe32(data + off);
    std::string type = FourCC(data + off + 4);
    size_t hdrSize = 8;
    if (boxSize == 1) {
      if (off + 16 > size) break;
      boxSize = ReadBe64(data + off + 8);
      hdrSize = 16;
    } else if (boxSize == 0) {
      boxSize = size - off;
    }
    if (boxSize < hdrSize || off + boxSize > size) break;

    const uint8_t* payload = data + off + hdrSize;
    size_t payloadSize = static_cast<size_t>(boxSize - hdrSize);

    if (type == "ftyp" && payloadSize >= 8) {
      meta.hasFtyp = true;
      meta.majorBrand = FourCC(payload);
      meta.minorVersion = ReadBe32(payload + 4);
      for (size_t p = 8; p + 4 <= payloadSize; p += 4) {
        meta.compatibleBrands.push_back(FourCC(payload + p));
      }
    } else if (type == "moov") {
      meta.hasMoov = true;
      ParseMp4Boxes(payload, payloadSize, depth + 1, meta, nullptr, nullptr);
    } else if (type == "mvhd" && payloadSize >= 20) {
      uint8_t version = payload[0];
      if (version == 0 && payloadSize >= 20) {
        meta.movieTimescale = ReadBe32(payload + 12);
        meta.movieDurationUnits = ReadBe32(payload + 16);
      } else if (version == 1 && payloadSize >= 32) {
        meta.movieTimescale = ReadBe32(payload + 20);
        meta.movieDurationUnits = ReadBe64(payload + 24);
      }
    } else if (type == "trak") {
      meta.tracks.emplace_back();
      ParseMp4Boxes(payload, payloadSize, depth + 1, meta, &meta.tracks.back(), nullptr);
    } else if (type == "tkhd" && curTrack && payloadSize >= 84) {
      uint8_t version = payload[0];
      if (version == 0) {
        curTrack->trackId = ReadBe32(payload + 12);
        curTrack->width = ReadBe32(payload + 76) >> 16;
        curTrack->height = ReadBe32(payload + 80) >> 16;
      } else if (version == 1 && payloadSize >= 96) {
        curTrack->trackId = ReadBe32(payload + 20);
        curTrack->width = ReadBe32(payload + 88) >> 16;
        curTrack->height = ReadBe32(payload + 92) >> 16;
      }
    } else if (type == "mdia" || type == "minf" || type == "stbl") {
      ParseMp4Boxes(payload, payloadSize, depth + 1, meta, curTrack, curFrag);
    } else if (type == "mdhd" && curTrack && payloadSize >= 20) {
      uint8_t version = payload[0];
      if (version == 0) {
        curTrack->timescale = ReadBe32(payload + 12);
        curTrack->durationUnits = ReadBe32(payload + 16);
      } else if (version == 1 && payloadSize >= 32) {
        curTrack->timescale = ReadBe32(payload + 20);
        curTrack->durationUnits = ReadBe64(payload + 24);
      }
    } else if (type == "hdlr" && curTrack && payloadSize >= 12) {
      curTrack->handlerType = FourCC(payload + 8);
    } else if (type == "stsd" && curTrack && payloadSize >= 16) {
      uint32_t entryCount = ReadBe32(payload + 4);
      if (entryCount > 0 && payloadSize >= 16) {
        curTrack->codecFourCC = FourCC(payload + 12);
      }
    } else if (type == "stsz" && curTrack && payloadSize >= 12) {
      curTrack->sampleCount = ReadBe32(payload + 8);
    } else if (type == "moof") {
      meta.isFragmented = true;
      meta.fragments.emplace_back();
      ParseMp4Boxes(payload, payloadSize, depth + 1, meta, nullptr, &meta.fragments.back());
    } else if (type == "mfhd" && curFrag && payloadSize >= 8) {
      curFrag->sequenceNumber = ReadBe32(payload + 4);
    } else if (type == "traf") {
      ParseMp4Boxes(payload, payloadSize, depth + 1, meta, curTrack, curFrag);
    } else if (type == "tfhd" && curFrag && payloadSize >= 8) {
      curFrag->trackId = ReadBe32(payload + 4);
    } else if (type == "tfdt" && curFrag && payloadSize >= 8) {
      uint8_t version = payload[0];
      if (version == 0 && payloadSize >= 8) {
        curFrag->baseMediaDecodeTime = ReadBe32(payload + 4);
      } else if (version == 1 && payloadSize >= 12) {
        curFrag->baseMediaDecodeTime = ReadBe64(payload + 4);
      }
    } else if (type == "trun" && curFrag && payloadSize >= 8) {
      uint32_t flags = (static_cast<uint32_t>(payload[1]) << 16) |
                       (static_cast<uint32_t>(payload[2]) << 8) | payload[3];
      uint32_t count = ReadBe32(payload + 4);
      curFrag->sampleCount += count;
      size_t pos = 8;
      if (flags & 0x000001u) pos += 4;  // data_offset
      if (flags & 0x000004u) pos += 4;  // first_sample_flags
      bool hasDur = (flags & 0x000100u) != 0;
      bool hasSz = (flags & 0x000200u) != 0;
      bool hasFl = (flags & 0x000400u) != 0;
      bool hasCto = (flags & 0x000800u) != 0;
      for (uint32_t i = 0; i < count && pos < payloadSize; ++i) {
        if (hasDur && pos + 4 <= payloadSize) {
          curFrag->totalSampleDuration += ReadBe32(payload + pos);
          pos += 4;
        }
        if (hasSz && pos + 4 <= payloadSize) pos += 4;
        if (hasFl && pos + 4 <= payloadSize) pos += 4;
        if (hasCto && pos + 4 <= payloadSize) pos += 4;
      }
    } else if (type == "mdat") {
      meta.totalMdatBytes += payloadSize;
      if (!meta.fragments.empty()) {
        meta.fragments.back().mdatPayloadBytes += payloadSize;
      }
    }

    off += static_cast<size_t>(boxSize);
  }
}

}  // namespace

std::optional<Mp4Metadata> ParseMp4Container(const uint8_t* data, size_t size) {
  if (!data || size < 8) return std::nullopt;
  Mp4Metadata meta;
  ParseMp4Boxes(data, size, 0, meta, nullptr, nullptr);
  if (!meta.hasFtyp && !meta.hasMoov && !meta.isFragmented) {
    return std::nullopt;
  }
  return meta;
}

std::optional<Mp4Metadata> ParseMp4Container(const std::vector<uint8_t>& bytes) {
  return ParseMp4Container(bytes.data(), bytes.size());
}

std::vector<uint8_t> BuildMinimalMp4(uint32_t width, uint32_t height,
                                     uint32_t timescale, uint32_t durationUnits,
                                     std::string_view videoCodecFourCC,
                                     const std::vector<uint8_t>& mdatPayload) {
  std::vector<uint8_t> out;
  // ftyp
  std::vector<uint8_t> ftypP;
  const char* brand = "isom";
  ftypP.insert(ftypP.end(), brand, brand + 4);
  WriteBe32(ftypP, 512);
  const char* compat = "isomiso2avc1mp41";
  ftypP.insert(ftypP.end(), compat, compat + 16);
  auto ftyp = WrapMp4Box("ftyp", ftypP);
  out.insert(out.end(), ftyp.begin(), ftyp.end());

  // mvhd (version 0, 100 bytes payload)
  std::vector<uint8_t> mvhdP(100, 0);
  mvhdP[12] = static_cast<uint8_t>((timescale >> 24) & 0xFF);
  mvhdP[13] = static_cast<uint8_t>((timescale >> 16) & 0xFF);
  mvhdP[14] = static_cast<uint8_t>((timescale >> 8) & 0xFF);
  mvhdP[15] = static_cast<uint8_t>(timescale & 0xFF);
  mvhdP[16] = static_cast<uint8_t>((durationUnits >> 24) & 0xFF);
  mvhdP[17] = static_cast<uint8_t>((durationUnits >> 16) & 0xFF);
  mvhdP[18] = static_cast<uint8_t>((durationUnits >> 8) & 0xFF);
  mvhdP[19] = static_cast<uint8_t>(durationUnits & 0xFF);
  auto mvhd = WrapMp4Box("mvhd", mvhdP);

  // tkhd (version 0, 84 bytes payload)
  std::vector<uint8_t> tkhdP(84, 0);
  tkhdP[3] = 0x03;  // track enabled + in movie
  tkhdP[15] = 1;    // track_ID = 1
  uint32_t wFp = width << 16;
  uint32_t hFp = height << 16;
  tkhdP[76] = static_cast<uint8_t>((wFp >> 24) & 0xFF);
  tkhdP[77] = static_cast<uint8_t>((wFp >> 16) & 0xFF);
  tkhdP[80] = static_cast<uint8_t>((hFp >> 24) & 0xFF);
  tkhdP[81] = static_cast<uint8_t>((hFp >> 16) & 0xFF);
  auto tkhd = WrapMp4Box("tkhd", tkhdP);

  // mdhd
  std::vector<uint8_t> mdhdP(24, 0);
  mdhdP[12] = static_cast<uint8_t>((timescale >> 24) & 0xFF);
  mdhdP[13] = static_cast<uint8_t>((timescale >> 16) & 0xFF);
  mdhdP[14] = static_cast<uint8_t>((timescale >> 8) & 0xFF);
  mdhdP[15] = static_cast<uint8_t>(timescale & 0xFF);
  mdhdP[16] = static_cast<uint8_t>((durationUnits >> 24) & 0xFF);
  mdhdP[17] = static_cast<uint8_t>((durationUnits >> 16) & 0xFF);
  mdhdP[18] = static_cast<uint8_t>((durationUnits >> 8) & 0xFF);
  mdhdP[19] = static_cast<uint8_t>(durationUnits & 0xFF);
  auto mdhd = WrapMp4Box("mdhd", mdhdP);

  // hdlr ("vide")
  std::vector<uint8_t> hdlrP(24, 0);
  std::memcpy(hdlrP.data() + 8, "vide", 4);
  auto hdlr = WrapMp4Box("hdlr", hdlrP);

  // stsd (1 sample entry с указанным FourCC)
  std::vector<uint8_t> sampleEntryP(16, 0);
  auto sampleEntry = WrapMp4Box(videoCodecFourCC, sampleEntryP);
  std::vector<uint8_t> stsdP(8, 0);
  stsdP[7] = 1;  // entry_count = 1
  stsdP.insert(stsdP.end(), sampleEntry.begin(), sampleEntry.end());
  auto stsd = WrapMp4Box("stsd", stsdP);

  // stsz (1 sample)
  std::vector<uint8_t> stszP(16, 0);
  stszP[11] = 1;  // sample_count = 1
  auto stsz = WrapMp4Box("stsz", stszP);

  std::vector<uint8_t> stblP;
  stblP.insert(stblP.end(), stsd.begin(), stsd.end());
  stblP.insert(stblP.end(), stsz.begin(), stsz.end());
  auto stbl = WrapMp4Box("stbl", stblP);
  auto minf = WrapMp4Box("minf", stbl);

  std::vector<uint8_t> mdiaP;
  mdiaP.insert(mdiaP.end(), mdhd.begin(), mdhd.end());
  mdiaP.insert(mdiaP.end(), hdlr.begin(), hdlr.end());
  mdiaP.insert(mdiaP.end(), minf.begin(), minf.end());
  auto mdia = WrapMp4Box("mdia", mdiaP);

  std::vector<uint8_t> trakP;
  trakP.insert(trakP.end(), tkhd.begin(), tkhd.end());
  trakP.insert(trakP.end(), mdia.begin(), mdia.end());
  auto trak = WrapMp4Box("trak", trakP);

  std::vector<uint8_t> moovP;
  moovP.insert(moovP.end(), mvhd.begin(), mvhd.end());
  moovP.insert(moovP.end(), trak.begin(), trak.end());
  auto moov = WrapMp4Box("moov", moovP);
  out.insert(out.end(), moov.begin(), moov.end());

  auto mdat = WrapMp4Box("mdat", mdatPayload);
  out.insert(out.end(), mdat.begin(), mdat.end());
  return out;
}

std::vector<uint8_t> BuildMinimalFmp4Segment(uint32_t seqNum, uint32_t trackId,
                                             uint64_t baseDecodeTime,
                                             uint32_t sampleCount,
                                             uint32_t defaultSampleDuration,
                                             const std::vector<uint8_t>& mdatPayload) {
  std::vector<uint8_t> mfhdP;
  WriteBe32(mfhdP, 0);  // version + flags
  WriteBe32(mfhdP, seqNum);
  auto mfhd = WrapMp4Box("mfhd", mfhdP);

  std::vector<uint8_t> tfhdP;
  WriteBe32(tfhdP, 0);
  WriteBe32(tfhdP, trackId);
  auto tfhd = WrapMp4Box("tfhd", tfhdP);

  std::vector<uint8_t> tfdtP;
  WriteBe32(tfdtP, 0x01000000u);  // version 1 (64-bit baseMediaDecodeTime)
  WriteBe32(tfdtP, static_cast<uint32_t>((baseDecodeTime >> 32) & 0xFFFFFFFFULL));
  WriteBe32(tfdtP, static_cast<uint32_t>(baseDecodeTime & 0xFFFFFFFFULL));
  auto tfdt = WrapMp4Box("tfdt", tfdtP);

  std::vector<uint8_t> trunP;
  WriteBe32(trunP, 0x00000100u);  // sample_duration_present
  WriteBe32(trunP, sampleCount);
  for (uint32_t i = 0; i < sampleCount; ++i) {
    WriteBe32(trunP, defaultSampleDuration);
  }
  auto trun = WrapMp4Box("trun", trunP);

  std::vector<uint8_t> trafP;
  trafP.insert(trafP.end(), tfhd.begin(), tfhd.end());
  trafP.insert(trafP.end(), tfdt.begin(), tfdt.end());
  trafP.insert(trafP.end(), trun.begin(), trun.end());
  auto traf = WrapMp4Box("traf", trafP);

  std::vector<uint8_t> moofP;
  moofP.insert(moofP.end(), mfhd.begin(), mfhd.end());
  moofP.insert(moofP.end(), traf.begin(), traf.end());
  auto moof = WrapMp4Box("moof", moofP);
  auto mdat = WrapMp4Box("mdat", mdatPayload);

  std::vector<uint8_t> out;
  out.insert(out.end(), moof.begin(), moof.end());
  out.insert(out.end(), mdat.begin(), mdat.end());
  return out;
}

//-----------------------------------------------------------------------------
// 2. Ogg (RFC 3533 CRC-32 + Opus/Vorbis)
//-----------------------------------------------------------------------------

uint32_t ComputeOggCrc32(const uint8_t* data, size_t len) noexcept {
  uint32_t crc = 0;
  for (size_t i = 0; i < len; ++i) {
    crc ^= static_cast<uint32_t>(data[i]) << 24;
    for (int b = 0; b < 8; ++b) {
      crc = (crc & 0x80000000u) ? ((crc << 1) ^ 0x04C11DB7u) : (crc << 1);
    }
  }
  return crc;
}

std::optional<OggContainerInfo> ParseOggContainer(const uint8_t* data, size_t size) {
  if (!data || size < 27) return std::nullopt;
  OggContainerInfo info;
  size_t off = 0;
  while (off + 27 <= size) {
    if (std::memcmp(data + off, "OggS", 4) != 0) break;
    if (data[off + 4] != 0) return std::nullopt;  // version must be 0
    OggPageInfo page;
    page.headerType = data[off + 5];
    page.granulePosition = ReadLe64(data + off + 6);
    page.serialNumber = ReadLe32(data + off + 14);
    page.pageSequence = ReadLe32(data + off + 18);
    uint32_t storedCrc = ReadLe32(data + off + 22);
    uint8_t pageSegments = data[off + 26];
    if (off + 27 + pageSegments > size) break;

    size_t bodyLen = 0;
    for (uint8_t i = 0; i < pageSegments; ++i) {
      bodyLen += data[off + 27 + i];
    }
    size_t totalPageLen = 27 + pageSegments + bodyLen;
    if (off + totalPageLen > size) break;

    // Проверка CRC-32 с обнулённым полем контрольной суммы (байты 22..25)
    std::vector<uint8_t> crcBuf(data + off, data + off + totalPageLen);
    crcBuf[22] = crcBuf[23] = crcBuf[24] = crcBuf[25] = 0;
    uint32_t calcCrc = ComputeOggCrc32(crcBuf.data(), crcBuf.size());
    page.crcValid = (calcCrc == storedCrc);
    if (!page.crcValid) info.allCrcValid = false;

    page.payload.assign(data + off + 27 + pageSegments,
                        data + off + totalPageLen);

    // Идентификация кодека по BOS-странице
    if (info.codec.empty() && (page.headerType & 0x02u)) {
      if (page.payload.size() >= 19 &&
          std::memcmp(page.payload.data(), "OpusHead", 8) == 0) {
        info.codec = "opus";
        info.channels = page.payload[9];
        info.opusPreSkip = static_cast<uint16_t>(page.payload[10] |
                                                 (static_cast<uint16_t>(page.payload[11]) << 8));
        info.sampleRate = ReadLe32(page.payload.data() + 12);
        if (info.sampleRate == 0) info.sampleRate = 48000;
      } else if (page.payload.size() >= 16 &&
                 page.payload[0] == 0x01 &&
                 std::memcmp(page.payload.data() + 1, "vorbis", 6) == 0) {
        info.codec = "vorbis";
        info.channels = page.payload[11];
        info.sampleRate = ReadLe32(page.payload.data() + 12);
      }
    }

    info.pages.push_back(std::move(page));
    off += totalPageLen;
  }
  if (info.pages.empty()) return std::nullopt;
  if (info.codec.empty()) info.codec = "unknown";
  return info;
}

std::optional<OggContainerInfo> ParseOggContainer(const std::vector<uint8_t>& bytes) {
  return ParseOggContainer(bytes.data(), bytes.size());
}

std::vector<uint8_t> BuildOggOpusPage(uint32_t serial, uint32_t seq, uint8_t flags,
                                      uint64_t granule,
                                      const std::vector<uint8_t>& payload) {
  std::vector<uint8_t> page;
  page.insert(page.end(), {'O', 'g', 'g', 'S'});
  page.push_back(0);  // version
  page.push_back(flags);
  WriteLe64(page, granule);
  WriteLe32(page, serial);
  WriteLe32(page, seq);
  WriteLe32(page, 0);  // CRC placeholder

  std::vector<uint8_t> lacing;
  size_t rem = payload.size();
  while (rem >= 255) {
    lacing.push_back(255);
    rem -= 255;
  }
  lacing.push_back(static_cast<uint8_t>(rem));
  page.push_back(static_cast<uint8_t>(lacing.size()));
  page.insert(page.end(), lacing.begin(), lacing.end());
  page.insert(page.end(), payload.begin(), payload.end());

  uint32_t crc = ComputeOggCrc32(page.data(), page.size());
  page[22] = static_cast<uint8_t>(crc & 0xFF);
  page[23] = static_cast<uint8_t>((crc >> 8) & 0xFF);
  page[24] = static_cast<uint8_t>((crc >> 16) & 0xFF);
  page[25] = static_cast<uint8_t>((crc >> 24) & 0xFF);
  return page;
}

//-----------------------------------------------------------------------------
// 3. FLAC STREAMINFO Demuxer
//-----------------------------------------------------------------------------

std::optional<FlacStreamInfo> ParseFlacHeader(const uint8_t* data, size_t size) {
  // "fLaC" (4) + block header (4) + STREAMINFO (34) = 42 bytes
  if (!data || size < 42 || std::memcmp(data, "fLaC", 4) != 0) {
    return std::nullopt;
  }
  uint8_t blockType = data[4] & 0x7Fu;
  uint32_t blockLen = (static_cast<uint32_t>(data[5]) << 16) |
                      (static_cast<uint32_t>(data[6]) << 8) | data[7];
  if (blockType != 0 || blockLen < 34) return std::nullopt;

  const uint8_t* s = data + 8;
  FlacStreamInfo info;
  info.minBlockSize = ReadBe16(s);
  info.maxBlockSize = ReadBe16(s + 2);
  info.minFrameSize = (static_cast<uint32_t>(s[4]) << 16) |
                      (static_cast<uint32_t>(s[5]) << 8) | s[6];
  info.maxFrameSize = (static_cast<uint32_t>(s[7]) << 16) |
                      (static_cast<uint32_t>(s[8]) << 8) | s[9];

  // Байты 10..17: sampleRate (20 bit) | channels-1 (3 bit) | bps-1 (5 bit) | totalSamples (36 bit)
  uint64_t packed = ReadBe64(s + 10);
  info.sampleRate = static_cast<uint32_t>((packed >> 44) & 0xFFFFFu);
  info.channels = static_cast<uint8_t>(((packed >> 41) & 0x7u) + 1);
  info.bitsPerSample = static_cast<uint8_t>(((packed >> 36) & 0x1Fu) + 1);
  info.totalSamples = packed & 0xFFFFFFFFFULL;
  if (info.sampleRate == 0) return std::nullopt;
  return info;
}

std::optional<FlacStreamInfo> ParseFlacHeader(const std::vector<uint8_t>& bytes) {
  return ParseFlacHeader(bytes.data(), bytes.size());
}

std::vector<uint8_t> BuildMinimalFlacHeader(uint32_t sampleRate, uint8_t channels,
                                            uint8_t bitsPerSample,
                                            uint64_t totalSamples) {
  std::vector<uint8_t> out = {'f', 'L', 'a', 'C', 0x80, 0x00, 0x00, 34};
  WriteBe16(out, 4096);  // minBlockSize
  WriteBe16(out, 4096);  // maxBlockSize
  out.insert(out.end(), {0, 0, 0, 0, 0, 0});  // min/max frame size
  uint64_t packed = (static_cast<uint64_t>(sampleRate & 0xFFFFFu) << 44) |
                    (static_cast<uint64_t>((channels > 0 ? channels - 1 : 0) & 0x7u) << 41) |
                    (static_cast<uint64_t>((bitsPerSample > 0 ? bitsPerSample - 1 : 15) & 0x1Fu) << 36) |
                    (totalSamples & 0xFFFFFFFFFULL);
  WriteBe32(out, static_cast<uint32_t>((packed >> 32) & 0xFFFFFFFFULL));
  WriteBe32(out, static_cast<uint32_t>(packed & 0xFFFFFFFFULL));
  for (int i = 0; i < 16; ++i) out.push_back(0);  // MD5
  return out;
}

}  // namespace media
