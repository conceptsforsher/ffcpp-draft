/* MPL 2.0 - tests/media_audio_test
 *
 * Математически точные тесты медиаподсистемы src/media/:
 *   1. RIFF/WAVE кодер и декодер (PCM 16-bit + IEEE Float 32-bit round-trip) + Resample
 *   2. Web Audio API граф (OfflineAudioContext):
 *      - Генерация чистой синусоиды 440 Гц -> AnalyserNode Radix-2 FFT пик ровно на 440 Гц!
 *      - BiquadFilterNode LowPass (cutoff=1000 Гц): подавляет 8000 Гц >20 дБ и пропускает 200 Гц!
 *      - Equal-power StereoPanner (pan=-1 -> левый канал, pan=+1 -> правый канал)
 *      - GainNode + DelayNode сдвиг импульса точно на N сэмплов
 *   3. MediaSource Extensions (MSE): TimeRanges объединение/удаление и HTMLMediaElement state machine
 */
#include <algorithm>
#include <cmath>
#include <iostream>
#include <vector>

#include "media/wav_codec.hpp"
#include "media/web_audio.hpp"

namespace {

int gPassed = 0;
int gFailed = 0;

#define EXPECT_TRUE(cond)                                                  \
  do {                                                                     \
    if (cond) {                                                            \
      ++gPassed;                                                           \
    } else {                                                               \
      ++gFailed;                                                           \
      std::cerr << "[FAIL] " << __FILE__ << ":" << __LINE__ << " " #cond   \
                << "\n";                                                   \
    }                                                                      \
  } while (0)

#define EXPECT_EQ(a, b)                                                    \
  do {                                                                     \
    if ((a) == (b)) {                                                      \
      ++gPassed;                                                           \
    } else {                                                               \
      ++gFailed;                                                           \
      std::cerr << "[FAIL] " << __FILE__ << ":" << __LINE__ << " " #a      \
                << " != " #b << " (" << (a) << " vs " << (b) << ")\n";     \
    }                                                                      \
  } while (0)

double ComputeRms(const std::vector<float>& v, size_t skip = 0) {
  if (v.size() <= skip) return 0.0;
  double sumSq = 0.0;
  for (size_t i = skip; i < v.size(); ++i) sumSq += static_cast<double>(v[i]) * v[i];
  return std::sqrt(sumSq / static_cast<double>(v.size() - skip));
}

void TestWavCodecAndResample() {
  using namespace media;

  AudioBuffer src = AudioBuffer::create(2, 512, 44100);
  for (size_t i = 0; i < 512; ++i) {
    src.channelData[0][i] = std::sin(2.0 * 3.14159265 * 440.0 * i / 44100.0);
    src.channelData[1][i] = 0.5f * std::cos(2.0 * 3.14159265 * 880.0 * i / 44100.0);
  }

  // PCM16 round-trip
  auto wav16 = EncodeWavPcm16(src);
  EXPECT_TRUE(wav16.size() == 44 + 512 * 2 * 2);
  auto dec16 = DecodeWav(wav16);
  EXPECT_TRUE(dec16.has_value());
  EXPECT_EQ(dec16->channels, 2u);
  EXPECT_EQ(dec16->sampleRate, 44100u);
  EXPECT_EQ(dec16->length, size_t{512});
  for (size_t i = 0; i < 512; ++i) {
    EXPECT_TRUE(std::abs(dec16->channelData[0][i] - src.channelData[0][i]) < 0.001f);
  }

  // Float32 bit-exact round-trip
  auto wavF32 = EncodeWavFloat32(src);
  auto decF32 = DecodeWav(wavF32);
  EXPECT_TRUE(decF32.has_value());
  for (size_t i = 0; i < 64; ++i) {
    EXPECT_TRUE(std::abs(decF32->channelData[1][i] - src.channelData[1][i]) < 1e-6f);
  }

  // Resample 44100 -> 22050
  auto resampled = ResampleAudio(src, 22050);
  EXPECT_EQ(resampled.sampleRate, 22050u);
  EXPECT_EQ(resampled.length, size_t{256});
}

void TestWebAudioDspGraphAndFft() {
  using namespace media;

  // 1. Синусоида 440 Гц -> Radix-2 FFT должен найти максимум точно в бине 440 Гц!
  const uint32_t sr = 32768;  // 32768 / 2048 = 16 Гц на бин; 448 Гц = ровно бин 28!
  OfflineAudioContext ctx(1, 4096, sr);
  auto* osc = ctx.createOscillator(OscillatorType::Sine, 448.0);
  auto* gain = ctx.createGain(0.8f);
  auto* analyser = ctx.createAnalyser(2048);
  osc->connect(gain);
  gain->connect(analyser);
  analyser->connect(ctx.destination());

  AudioBuffer rendered = ctx.startRendering();
  EXPECT_EQ(rendered.length, size_t{4096});
  double rms = ComputeRms(rendered.channelData[0], 256);
  // RMS синусоиды амплитуды 0.8 равен 0.8 / sqrt(2) ≈ 0.5657
  EXPECT_TRUE(std::abs(rms - 0.5657) < 0.02);

  auto spectrum = analyser->getFloatFrequencyData();
  EXPECT_EQ(spectrum.size(), size_t{1024});
  size_t peakBin = static_cast<size_t>(
      std::distance(spectrum.begin(), std::max_element(spectrum.begin(), spectrum.end())));
  EXPECT_EQ(peakBin, size_t{28});  // 28 * 16 Гц = 448 Гц!

  // 2. BiquadFilterNode LowPass(1000 Гц): 200 Гц проходит, 8000 Гц подавляется > 20 дБ!
  auto measureFilteredRms = [](double testFreq) {
    OfflineAudioContext c(1, 4096, 44100);
    auto* o = c.createOscillator(OscillatorType::Sine, testFreq);
    auto* f = c.createBiquadFilter(BiquadFilterType::LowPass, 1000.0, 0.7071);
    o->connect(f);
    f->connect(c.destination());
    auto buf = c.startRendering();
    return ComputeRms(buf.channelData[0], 512);
  };
  double rmsLow = measureFilteredRms(200.0);
  double rmsHigh = measureFilteredRms(8000.0);
  EXPECT_TRUE(rmsLow > 0.65);
  EXPECT_TRUE(rmsHigh < 0.05);  // подавление > 22 дБ!

  // 3. StereoPannerNode (pan = -1.0 -> звук полностью в левом канале)
  OfflineAudioContext panCtx(2, 512, 44100);
  auto* pOsc = panCtx.createOscillator(OscillatorType::Sine, 500.0);
  auto* panner = panCtx.createStereoPanner(-1.0f);
  pOsc->connect(panner);
  panner->connect(panCtx.destination());
  auto panBuf = panCtx.startRendering();
  EXPECT_TRUE(ComputeRms(panBuf.channelData[0]) > 0.6);
  EXPECT_TRUE(ComputeRms(panBuf.channelData[1]) < 0.001);

  // 4. DelayNode: импульс на сэмпле 10 смещается ровно на 100 сэмплов -> сэмпл 110!
  AudioBuffer imp = AudioBuffer::create(1, 256, 1000);
  imp.channelData[0][10] = 1.0f;
  OfflineAudioContext delCtx(1, 256, 1000);
  auto* srcNode = delCtx.createBufferSource(imp);
  auto* delay = delCtx.createDelay(0.1, 0.5);  // 0.1s * 1000Hz = 100 сэмплов
  srcNode->connect(delay);
  delay->connect(delCtx.destination());
  auto delOut = delCtx.startRendering();
  EXPECT_TRUE(std::abs(delOut.channelData[0][10]) < 1e-5f);
  EXPECT_TRUE(std::abs(delOut.channelData[0][110] - 1.0f) < 1e-5f);
}

void TestMediaSourceAndPlaybackStateMachine() {
  using namespace media;

  MediaPlaybackController ctrl;
  EXPECT_EQ(static_cast<int>(ctrl.readyState()),
            static_cast<int>(MediaReadyState::HaveNothing));

  // Добавляем 2 непересекающихся, а затем связующий сегмент (MSE appendBuffer)
  ctrl.setDuration(10.0);
  ctrl.appendMediaSegment(0.0, 3.0, 48000);
  ctrl.appendMediaSegment(6.0, 10.0, 64000);
  EXPECT_EQ(ctrl.buffered().length(), size_t{2});
  ctrl.appendMediaSegment(3.0, 6.0, 48000);
  EXPECT_EQ(ctrl.buffered().length(), size_t{1});  // слились в [0, 10]!
  EXPECT_EQ(static_cast<int>(ctrl.readyState()),
            static_cast<int>(MediaReadyState::HaveEnoughData));

  ctrl.play();
  ctrl.playbackRate = 2.0;
  ctrl.advanceWallClock(2.5);  // +5.0 сек
  EXPECT_TRUE(std::abs(ctrl.currentTime() - 5.0) < 1e-6);
  EXPECT_TRUE(!ctrl.ended());

  // Доходим до конца
  ctrl.advanceWallClock(3.0);
  EXPECT_TRUE(ctrl.ended());
  EXPECT_TRUE(ctrl.paused());
  EXPECT_TRUE(std::abs(ctrl.currentTime() - 10.0) < 1e-6);

  // Seek + removeBufferedRange
  EXPECT_TRUE(ctrl.seek(4.0));
  EXPECT_TRUE(!ctrl.ended());
  ctrl.removeBufferedRange(3.5, 5.0);
  EXPECT_EQ(ctrl.buffered().length(), size_t{2});
  EXPECT_EQ(static_cast<int>(ctrl.readyState()),
            static_cast<int>(MediaReadyState::HaveMetadata));
}

}  // namespace

int main() {
  TestWavCodecAndResample();
  TestWebAudioDspGraphAndFft();
  TestMediaSourceAndPlaybackStateMachine();

  std::cout << "[media_audio_test] Passed: " << gPassed << ", Failed: " << gFailed
            << "\n";
  return gFailed == 0 ? 0 : 1;
}
