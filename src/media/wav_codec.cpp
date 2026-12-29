/* MPL 2.0 - media/wav_codec
 *
 * Реализация RIFF/WAVE декодера/кодера и ресэмплера для AudioBuffer.
 */
#include "media/wav_codec.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace media {

namespace {

uint16_t ReadLe16(const uint8_t* p) noexcept {
  return static_cast<uint16_t>(p[0] | (static_cast<uint16_t>(p[1]) << 8));
}

uint32_t ReadLe32(const uint8_t* p) noexcept {
  return static_cast<uint32_t>(p[0]) |
         (static_cast<uint32_t>(p[1]) << 8) |
         (static_cast<uint32_t>(p[2]) << 16) |
         (static_cast<uint32_t>(p[3]) << 24);
}

void WriteLe16(std::vector<uint8_t>& out, uint16_t v) {
  out.push_back(static_cast<uint8_t>(v & 0xFF));
  out.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
}

void WriteLe32(std::vector<uint8_t>& out, uint32_t v) {
  out.push_back(static_cast<uint8_t>(v & 0xFF));
  out.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
  out.push_back(static_cast<uint8_t>((v >> 16) & 0xFF));
  out.push_back(static_cast<uint8_t>((v >> 24) & 0xFF));
}

}  // namespace

AudioBuffer AudioBuffer::create(uint32_t ch, size_t len, uint32_t sr) {
  AudioBuffer b;
  b.sampleRate = sr > 0 ? sr : 44100;
  b.channels = std::max<uint32_t>(1, ch);
  b.length = len;
  b.channelData.assign(b.channels, std::vector<float>(len, 0.0f));
  return b;
}

std::optional<AudioBuffer> DecodeWav(const uint8_t* data, size_t size) {
  if (!data || size < 44) return std::nullopt;
  if (std::memcmp(data, "RIFF", 4) != 0 || std::memcmp(data + 8, "WAVE", 4) != 0) {
    return std::nullopt;
  }

  uint16_t audioFormat = 0;
  uint16_t numChannels = 0;
  uint32_t sampleRate = 0;
  uint16_t bitsPerSample = 0;
  bool hasFmt = false;

  const uint8_t* pcmPtr = nullptr;
  size_t pcmSize = 0;

  size_t pos = 12;
  while (pos + 8 <= size) {
    const char* chunkId = reinterpret_cast<const char*>(data + pos);
    uint32_t chunkSize = ReadLe32(data + pos + 4);
    pos += 8;
    if (pos + chunkSize > size) return std::nullopt;

    if (std::memcmp(chunkId, "fmt ", 4) == 0 && chunkSize >= 16) {
      audioFormat = ReadLe16(data + pos + 0);
      numChannels = ReadLe16(data + pos + 2);
      sampleRate = ReadLe32(data + pos + 4);
      bitsPerSample = ReadLe16(data + pos + 14);
      hasFmt = true;
    } else if (std::memcmp(chunkId, "data", 4) == 0) {
      pcmPtr = data + pos;
      pcmSize = chunkSize;
    }
    pos += chunkSize + (chunkSize & 1U);  // RIFF чётное выравнивание
  }

  if (!hasFmt || !pcmPtr || numChannels == 0 || numChannels > 16 ||
      sampleRate == 0 || bitsPerSample == 0) {
    return std::nullopt;
  }

  bool isPcm = (audioFormat == 1 &&
                (bitsPerSample == 8 || bitsPerSample == 16 || bitsPerSample == 24));
  bool isFloat = (audioFormat == 3 && bitsPerSample == 32);
  if (!isPcm && !isFloat) return std::nullopt;

  size_t bytesPerSample = bitsPerSample / 8;
  size_t frameSize = bytesPerSample * numChannels;
  if (frameSize == 0) return std::nullopt;
  size_t numFrames = pcmSize / frameSize;

  AudioBuffer buf = AudioBuffer::create(numChannels, numFrames, sampleRate);
  for (size_t f = 0; f < numFrames; ++f) {
    for (uint16_t c = 0; c < numChannels; ++c) {
      const uint8_t* sp = pcmPtr + f * frameSize + c * bytesPerSample;
      float sample = 0.0f;
      if (isFloat) {
        std::memcpy(&sample, sp, 4);
      } else if (bitsPerSample == 8) {
        sample = (static_cast<float>(sp[0]) - 128.0f) / 128.0f;
      } else if (bitsPerSample == 16) {
        int16_t s16 = static_cast<int16_t>(ReadLe16(sp));
        sample = static_cast<float>(s16) / 32768.0f;
      } else if (bitsPerSample == 24) {
        int32_t s24 = static_cast<int32_t>(sp[0]) |
                      (static_cast<int32_t>(sp[1]) << 8) |
                      (static_cast<int32_t>(sp[2]) << 16);
        if (s24 & 0x800000) s24 |= ~0xFFFFFF;  // расширение знака
        sample = static_cast<float>(s24) / 8388608.0f;
      }
      buf.channelData[c][f] = sample;
    }
  }
  return buf;
}

std::optional<AudioBuffer> DecodeWav(const std::vector<uint8_t>& bytes) {
  return DecodeWav(bytes.data(), bytes.size());
}

std::vector<uint8_t> EncodeWavPcm16(const AudioBuffer& buf) {
  if (!buf.valid()) return {};
  const uint16_t ch = static_cast<uint16_t>(buf.channels);
  const uint32_t sr = buf.sampleRate;
  const uint32_t dataBytes = static_cast<uint32_t>(buf.length * ch * 2);

  std::vector<uint8_t> out;
  out.reserve(44 + dataBytes);
  out.insert(out.end(), {'R', 'I', 'F', 'F'});
  WriteLe32(out, 36 + dataBytes);
  out.insert(out.end(), {'W', 'A', 'V', 'E'});

  // fmt chunk
  out.insert(out.end(), {'f', 'm', 't', ' '});
  WriteLe32(out, 16);
  WriteLe16(out, 1);  // PCM
  WriteLe16(out, ch);
  WriteLe32(out, sr);
  WriteLe32(out, sr * ch * 2);
  WriteLe16(out, static_cast<uint16_t>(ch * 2));
  WriteLe16(out, 16);

  // data chunk
  out.insert(out.end(), {'d', 'a', 't', 'a'});
  WriteLe32(out, dataBytes);
  for (size_t f = 0; f < buf.length; ++f) {
    for (uint16_t c = 0; c < ch; ++c) {
      float s = std::clamp(buf.channelData[c][f], -1.0f, 1.0f);
      int16_t v = static_cast<int16_t>(std::lrintf(s * 32767.0f));
      WriteLe16(out, static_cast<uint16_t>(v));
    }
  }
  return out;
}

std::vector<uint8_t> EncodeWavFloat32(const AudioBuffer& buf) {
  if (!buf.valid()) return {};
  const uint16_t ch = static_cast<uint16_t>(buf.channels);
  const uint32_t sr = buf.sampleRate;
  const uint32_t dataBytes = static_cast<uint32_t>(buf.length * ch * 4);

  std::vector<uint8_t> out;
  out.reserve(44 + dataBytes);
  out.insert(out.end(), {'R', 'I', 'F', 'F'});
  WriteLe32(out, 36 + dataBytes);
  out.insert(out.end(), {'W', 'A', 'V', 'E'});

  out.insert(out.end(), {'f', 'm', 't', ' '});
  WriteLe32(out, 16);
  WriteLe16(out, 3);  // IEEE Float
  WriteLe16(out, ch);
  WriteLe32(out, sr);
  WriteLe32(out, sr * ch * 4);
  WriteLe16(out, static_cast<uint16_t>(ch * 4));
  WriteLe16(out, 32);

  out.insert(out.end(), {'d', 'a', 't', 'a'});
  WriteLe32(out, dataBytes);
  for (size_t f = 0; f < buf.length; ++f) {
    for (uint16_t c = 0; c < ch; ++c) {
      uint32_t bits = 0;
      float s = buf.channelData[c][f];
      std::memcpy(&bits, &s, 4);
      WriteLe32(out, bits);
    }
  }
  return out;
}

AudioBuffer ResampleAudio(const AudioBuffer& src, uint32_t targetSampleRate) {
  if (!src.valid() || targetSampleRate == 0) return {};
  if (src.sampleRate == targetSampleRate) return src;

  double ratio = static_cast<double>(src.sampleRate) / static_cast<double>(targetSampleRate);
  size_t dstLen = static_cast<size_t>(std::llround(static_cast<double>(src.length) / ratio));
  AudioBuffer dst = AudioBuffer::create(src.channels, dstLen, targetSampleRate);

  for (uint32_t c = 0; c < src.channels; ++c) {
    for (size_t i = 0; i < dstLen; ++i) {
      double srcPos = static_cast<double>(i) * ratio;
      size_t i0 = static_cast<size_t>(std::floor(srcPos));
      size_t i1 = std::min(src.length - 1, i0 + 1);
      float frac = static_cast<float>(srcPos - static_cast<double>(i0));
      if (i0 < src.length) {
        dst.channelData[c][i] =
            src.channelData[c][i0] * (1.0f - frac) + src.channelData[c][i1] * frac;
      }
    }
  }
  return dst;
}

}  // namespace media
