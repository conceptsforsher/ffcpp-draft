/* MPL 2.0 - media/wav_codec
 *
 * Реализация декодера и кодера RIFF/WAVE (архитектурный перевод
 * dom/media/wave/WaveDecoder.cpp и WaveDemuxer.cpp из Mozilla Firefox):
 *   - Чтение/запись WAV: PCM 8-bit unsigned, 16-bit signed, 24-bit signed,
 *     IEEE 754 float 32-bit, mono/stereo/multi-channel
 *   - Канонический буфер AudioBuffer (planar float32 [-1.0 .. +1.0])
 *   - Линейный ресэмплер частоты дискретизации и микширование каналов
 */
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace media {

// Планарный многоканальный аудиобуфер (аналог dom::AudioBuffer в Web Audio API).
struct AudioBuffer {
  uint32_t sampleRate{44100};
  uint32_t channels{1};
  size_t length{0};  // количество сэмплов (кадров) в каждом канале
  // channels x length, значения в диапазоне [-1.0, 1.0]
  std::vector<std::vector<float>> channelData;

  static AudioBuffer create(uint32_t channels, size_t length, uint32_t sampleRate = 44100);
  double durationSeconds() const noexcept {
    return sampleRate > 0 ? static_cast<double>(length) / static_cast<double>(sampleRate) : 0.0;
  }
  bool valid() const noexcept {
    return sampleRate > 0 && channels > 0 && channelData.size() == channels;
  }
};

// Декодирование RIFF/WAVE (PCM 8/16/24-bit, IEEE Float 32-bit) в AudioBuffer.
std::optional<AudioBuffer> DecodeWav(const uint8_t* data, size_t size);
std::optional<AudioBuffer> DecodeWav(const std::vector<uint8_t>& bytes);

// Кодирование AudioBuffer в RIFF/WAVE (PCM 16-bit или IEEE Float 32-bit).
std::vector<uint8_t> EncodeWavPcm16(const AudioBuffer& buf);
std::vector<uint8_t> EncodeWavFloat32(const AudioBuffer& buf);

// Линейный ресэмплинг AudioBuffer к новой частоте дискретизации.
AudioBuffer ResampleAudio(const AudioBuffer& src, uint32_t targetSampleRate);

}  // namespace media
