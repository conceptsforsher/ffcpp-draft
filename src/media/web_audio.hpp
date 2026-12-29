/* MPL 2.0 - media/web_audio
 *
 * Реализация Web Audio API DSP-графа и MediaSource / HTMLMediaElement State Machine
 * (архитектурный перевод dom/media/webaudio/AudioNodeEngine.cpp,
 * BiquadFilterNode.cpp, OscillatorNode.cpp, AnalyserNode.cpp,
 * dom/media/mediasource/SourceBuffer.cpp из Mozilla Firefox):
 *   - OfflineAudioContext с квантом рендеринга 128 сэмплов (стандарт W3C Web Audio)
 *   - Узлы графа: OscillatorNode (Sine/Square/Sawtooth/Triangle),
 *     AudioBufferSourceNode, GainNode, BiquadFilterNode (LowPass/HighPass/BandPass/Notch,
 *     точные формулы Robert Bristow-Johnson Audio EQ Cookbook), DelayNode,
 *     StereoPannerNode (equal-power panning) и AnalyserNode (Radix-2 Cooley-Tukey FFT)
 *   - MediaSource / SourceBuffer / TimeRanges + HTMLMediaElement state machine
 */
#pragma once

#include <complex>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "media/wav_codec.hpp"

namespace media {

//-----------------------------------------------------------------------------
// Radix-2 FFT (для AnalyserNode и спектрального анализа)
//-----------------------------------------------------------------------------

void ComputeFftRadix2(std::vector<std::complex<double>>& data);
std::vector<float> ComputeMagnitudeSpectrumDb(const std::vector<float>& samples,
                                            size_t fftSize);

//-----------------------------------------------------------------------------
// Web Audio API граф обработки (квант рендеринга 128 сэмплов)
//-----------------------------------------------------------------------------

constexpr size_t kRenderQuantumFrames = 128;

class AudioNode {
 public:
  explicit AudioNode(uint32_t sampleRate) : mSampleRate(sampleRate) {}
  virtual ~AudioNode() = default;

  void connect(AudioNode* destination);
  uint32_t sampleRate() const noexcept { return mSampleRate; }

  // Обработка одного кванта длиной frameCount (обычно 128) из входа в выход.
  virtual void processQuantum(const std::vector<std::vector<float>>& input,
                              std::vector<std::vector<float>>& output,
                              size_t frameCount, size_t startFrame) = 0;

  const std::vector<AudioNode*>& inputs() const noexcept { return mInputs; }

 protected:
  uint32_t mSampleRate{44100};
  std::vector<AudioNode*> mInputs;
  std::vector<AudioNode*> mOutputs;
};

enum class OscillatorType : uint8_t {
  Sine = 0,
  Square,
  Sawtooth,
  Triangle,
};

class OscillatorNode : public AudioNode {
 public:
  OscillatorNode(uint32_t sampleRate, OscillatorType type = OscillatorType::Sine,
                 double frequencyHz = 440.0);

  OscillatorType type{OscillatorType::Sine};
  double frequencyHz{440.0};
  double detuneCents{0.0};

  void processQuantum(const std::vector<std::vector<float>>& input,
                      std::vector<std::vector<float>>& output,
                      size_t frameCount, size_t startFrame) override;

 private:
  double mPhase{0.0};
};

class AudioBufferSourceNode : public AudioNode {
 public:
  AudioBufferSourceNode(uint32_t sampleRate, AudioBuffer buffer);

  bool loop{false};
  double playbackRate{1.0};

  void processQuantum(const std::vector<std::vector<float>>& input,
                      std::vector<std::vector<float>>& output,
                      size_t frameCount, size_t startFrame) override;

 private:
  AudioBuffer mBuffer;
  double mCursor{0.0};
};

class GainNode : public AudioNode {
 public:
  explicit GainNode(uint32_t sampleRate, float gain = 1.0f)
      : AudioNode(sampleRate), gain(gain) {}

  float gain{1.0f};

  void processQuantum(const std::vector<std::vector<float>>& input,
                      std::vector<std::vector<float>>& output,
                      size_t frameCount, size_t startFrame) override;
};

enum class BiquadFilterType : uint8_t {
  LowPass = 0,
  HighPass,
  BandPass,
  Notch,
};

// Фильтр второго порядка IIR (RBJ Audio EQ Cookbook / dom/media/webaudio/blink/Biquad.cpp).
class BiquadFilterNode : public AudioNode {
 public:
  BiquadFilterNode(uint32_t sampleRate,
                   BiquadFilterType type = BiquadFilterType::LowPass,
                   double cutoffHz = 1000.0, double q = 0.70710678);

  BiquadFilterType type{BiquadFilterType::LowPass};
  double frequencyHz{1000.0};
  double qFactor{0.70710678};

  void updateCoefficients();
  void processQuantum(const std::vector<std::vector<float>>& input,
                      std::vector<std::vector<float>>& output,
                      size_t frameCount, size_t startFrame) override;

 private:
  double mB0{1.0}, mB1{0.0}, mB2{0.0}, mA1{0.0}, mA2{0.0};
  // Состояние линии задержки по каналам (Direct Form II Transposed)
  std::vector<double> mZ1;
  std::vector<double> mZ2;
};

class DelayNode : public AudioNode {
 public:
  DelayNode(uint32_t sampleRate, double delaySeconds = 0.1,
            double maxDelaySeconds = 1.0);

  double delaySeconds{0.1};

  void processQuantum(const std::vector<std::vector<float>>& input,
                      std::vector<std::vector<float>>& output,
                      size_t frameCount, size_t startFrame) override;

 private:
  std::vector<std::vector<float>> mRing;
  size_t mWriteIdx{0};
};

class StereoPannerNode : public AudioNode {
 public:
  explicit StereoPannerNode(uint32_t sampleRate, float pan = 0.0f)
      : AudioNode(sampleRate), pan(pan) {}

  float pan{0.0f};  // [-1.0 (левый) .. +1.0 (правый)]

  void processQuantum(const std::vector<std::vector<float>>& input,
                      std::vector<std::vector<float>>& output,
                      size_t frameCount, size_t startFrame) override;
};

// Компрессор динамического диапазона (W3C Web Audio §2.26 DynamicsCompressorNode).
class DynamicsCompressorNode : public AudioNode {
 public:
  explicit DynamicsCompressorNode(uint32_t sampleRate,
                                  float thresholdDb = -24.0f,
                                  float kneeDb = 30.0f,
                                  float ratio = 12.0f,
                                  float attackSec = 0.003f,
                                  float releaseSec = 0.25f)
      : AudioNode(sampleRate),
        thresholdDb(thresholdDb),
        kneeDb(kneeDb),
        ratio(ratio),
        attackSec(attackSec),
        releaseSec(releaseSec) {}

  float thresholdDb{-24.0f};
  float kneeDb{30.0f};
  float ratio{12.0f};
  float attackSec{0.003f};
  float releaseSec{0.25f};
  float reductionDb() const noexcept { return mLastReductionDb; }

  void processQuantum(const std::vector<std::vector<float>>& input,
                      std::vector<std::vector<float>>& output,
                      size_t frameCount, size_t startFrame) override;

 private:
  float mEnvDb{-100.0f};
  float mLastReductionDb{0.0f};
};

class AnalyserNode : public AudioNode {
 public:
  explicit AnalyserNode(uint32_t sampleRate, size_t fftSize = 1024);

  size_t fftSize() const noexcept { return mFftSize; }
  std::vector<float> getFloatFrequencyData() const;
  const std::vector<float>& timeDomainSamples() const noexcept { return mLastSamples; }

  void processQuantum(const std::vector<std::vector<float>>& input,
                      std::vector<std::vector<float>>& output,
                      size_t frameCount, size_t startFrame) override;

 private:
  size_t mFftSize{1024};
  std::vector<float> mLastSamples;
};

class AudioDestinationNode : public AudioNode {
 public:
  explicit AudioDestinationNode(uint32_t sampleRate) : AudioNode(sampleRate) {}
  void processQuantum(const std::vector<std::vector<float>>& input,
                      std::vector<std::vector<float>>& output,
                      size_t frameCount, size_t startFrame) override;
};

// Автономный рендерер графа Web Audio API (OfflineAudioContext).
class OfflineAudioContext {
 public:
  OfflineAudioContext(uint32_t channels, size_t length, uint32_t sampleRate);

  AudioDestinationNode* destination() noexcept { return mDest.get(); }
  uint32_t sampleRate() const noexcept { return mSampleRate; }

  OscillatorNode* createOscillator(OscillatorType type = OscillatorType::Sine,
                                   double freqHz = 440.0);
  AudioBufferSourceNode* createBufferSource(AudioBuffer buf);
  GainNode* createGain(float gain = 1.0f);
  BiquadFilterNode* createBiquadFilter(BiquadFilterType type, double cutoffHz,
                                       double q = 0.70710678);
  DelayNode* createDelay(double delaySeconds, double maxDelaySeconds = 1.0);
  StereoPannerNode* createStereoPanner(float pan = 0.0f);
  DynamicsCompressorNode* createDynamicsCompressor(
      float thresholdDb = -24.0f, float kneeDb = 30.0f,
      float ratio = 12.0f, float attackSec = 0.003f,
      float releaseSec = 0.25f);
  AnalyserNode* createAnalyser(size_t fftSize = 1024);

  // Топологический рендеринг графа квантами по 128 сэмплов.
  AudioBuffer startRendering();

 private:
  void RenderNode(AudioNode* node, size_t frameCount, size_t startFrame,
                  std::vector<std::vector<float>>& outBuf);

  uint32_t mChannels;
  size_t mLength;
  uint32_t mSampleRate;
  std::unique_ptr<AudioDestinationNode> mDest;
  std::vector<std::unique_ptr<AudioNode>> mNodes;
};

//-----------------------------------------------------------------------------
// MediaSource Extensions (MSE) + HTMLMediaElement State Machine
//-----------------------------------------------------------------------------

struct TimeRange {
  double start{0.0};
  double end{0.0};
};

// Объединённый отсортированный список временных интервалов (TimeRanges).
class TimeRanges {
 public:
  void add(double start, double end);
  void remove(double start, double end);
  bool contains(double timeSec) const noexcept;
  size_t length() const noexcept { return mRanges.size(); }
  const std::vector<TimeRange>& ranges() const noexcept { return mRanges; }

 private:
  std::vector<TimeRange> mRanges;
};

enum class MediaReadyState : uint8_t {
  HaveNothing = 0,
  HaveMetadata = 1,
  HaveCurrentData = 2,
  HaveFutureData = 3,
  HaveEnoughData = 4,
};

// Конечный автомат воспроизведения медиаэлемента (<audio>/<video> + MSE SourceBuffer).
class MediaPlaybackController {
 public:
  void appendMediaSegment(double startSec, double endSec, size_t byteSize);
  void removeBufferedRange(double startSec, double endSec);
  void setDuration(double durationSec);

  void play();
  void pause();
  bool seek(double targetSec);
  void advanceWallClock(double deltaSec);

  bool paused() const noexcept { return mPaused; }
  bool ended() const noexcept { return mEnded; }
  double currentTime() const noexcept { return mCurrentTime; }
  double duration() const noexcept { return mDuration; }
  double playbackRate{1.0};
  float volume{1.0f};
  bool muted{false};
  bool loop{false};

  MediaReadyState readyState() const noexcept;
  const TimeRanges& buffered() const noexcept { return mBuffered; }
  size_t totalBufferedBytes() const noexcept { return mTotalBytes; }

 private:
  TimeRanges mBuffered;
  double mCurrentTime{0.0};
  double mDuration{0.0};
  size_t mTotalBytes{0};
  bool mPaused{true};
  bool mEnded{false};
};

}  // namespace media
