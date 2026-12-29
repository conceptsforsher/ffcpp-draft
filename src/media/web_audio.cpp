/* MPL 2.0 - media/web_audio
 *
 * Реализация Web Audio API DSP-графа (Radix-2 FFT, RBJ BiquadFilter,
 * Oscillator, Gain, Delay, Equal-Power StereoPanner, AnalyserNode,
 * OfflineAudioContext) и MediaSource / HTMLMediaElement State Machine.
 */
#include "media/web_audio.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <unordered_map>

namespace media {

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kTwoPi = 2.0 * kPi;

size_t NextPowerOfTwo(size_t n) {
  size_t p = 1;
  while (p < n) p <<= 1;
  return p;
}

}  // namespace

//-----------------------------------------------------------------------------
// Radix-2 Cooley-Tukey FFT
//-----------------------------------------------------------------------------

void ComputeFftRadix2(std::vector<std::complex<double>>& data) {
  const size_t n = data.size();
  if (n <= 1 || (n & (n - 1)) != 0) return;

  // Перестановка с реверсированием битов (bit-reversal permutation)
  for (size_t i = 1, j = 0; i < n; ++i) {
    size_t bit = n >> 1;
    for (; j & bit; bit >>= 1) j ^= bit;
    j ^= bit;
    if (i < j) std::swap(data[i], data[j]);
  }

  for (size_t len = 2; len <= n; len <<= 1) {
    double angle = -kTwoPi / static_cast<double>(len);
    std::complex<double> wlen(std::cos(angle), std::sin(angle));
    for (size_t i = 0; i < n; i += len) {
      std::complex<double> w(1.0, 0.0);
      for (size_t j = 0; j < len / 2; ++j) {
        std::complex<double> u = data[i + j];
        std::complex<double> v = data[i + j + len / 2] * w;
        data[i + j] = u + v;
        data[i + j + len / 2] = u - v;
        w *= wlen;
      }
    }
  }
}

std::vector<float> ComputeMagnitudeSpectrumDb(const std::vector<float>& samples,
                                            size_t fftSize) {
  size_t n = std::max<size_t>(32, NextPowerOfTwo(fftSize));
  std::vector<std::complex<double>> buf(n, {0.0, 0.0});
  size_t copyN = std::min(samples.size(), n);
  // Окно Блэкмана (Blackman window, как в спецификации W3C Web Audio AnalyserNode)
  for (size_t i = 0; i < copyN; ++i) {
    double x = static_cast<double>(i) / static_cast<double>(n - 1);
    double win = 0.42 - 0.5 * std::cos(kTwoPi * x) + 0.08 * std::cos(2.0 * kTwoPi * x);
    buf[i] = {static_cast<double>(samples[i]) * win, 0.0};
  }
  ComputeFftRadix2(buf);

  std::vector<float> db(n / 2);
  double scale = 1.0 / static_cast<double>(n);
  for (size_t k = 0; k < n / 2; ++k) {
    double mag = std::abs(buf[k]) * scale;
    double valDb = (mag > 1e-12) ? (20.0 * std::log10(mag)) : -160.0;
    db[k] = static_cast<float>(valDb);
  }
  return db;
}

//-----------------------------------------------------------------------------
// Узлы Web Audio API
//-----------------------------------------------------------------------------

void AudioNode::connect(AudioNode* destination) {
  if (!destination || destination == this) return;
  if (std::find(mOutputs.begin(), mOutputs.end(), destination) == mOutputs.end()) {
    mOutputs.push_back(destination);
  }
  if (std::find(destination->mInputs.begin(), destination->mInputs.end(), this) ==
      destination->mInputs.end()) {
    destination->mInputs.push_back(this);
  }
}

OscillatorNode::OscillatorNode(uint32_t sampleRate, OscillatorType t, double freqHz)
    : AudioNode(sampleRate), type(t), frequencyHz(freqHz) {}

void OscillatorNode::processQuantum(const std::vector<std::vector<float>>& /*input*/,
                                    std::vector<std::vector<float>>& output,
                                    size_t frameCount, size_t /*startFrame*/) {
  double effFreq = frequencyHz * std::pow(2.0, detuneCents / 1200.0);
  double phaseInc = effFreq / static_cast<double>(mSampleRate);

  for (size_t i = 0; i < frameCount; ++i) {
    double s = 0.0;
    switch (type) {
      case OscillatorType::Sine:
        s = std::sin(kTwoPi * mPhase);
        break;
      case OscillatorType::Square:
        s = (mPhase < 0.5) ? 1.0 : -1.0;
        break;
      case OscillatorType::Sawtooth:
        s = 2.0 * mPhase - 1.0;
        break;
      case OscillatorType::Triangle:
        s = 1.0 - 4.0 * std::abs(std::round(mPhase - 0.25) - (mPhase - 0.25));
        break;
    }
    float sf = static_cast<float>(s);
    for (auto& ch : output) ch[i] = sf;
    mPhase += phaseInc;
    if (mPhase >= 1.0) mPhase -= std::floor(mPhase);
  }
}

AudioBufferSourceNode::AudioBufferSourceNode(uint32_t sampleRate, AudioBuffer buffer)
    : AudioNode(sampleRate), mBuffer(std::move(buffer)) {}

void AudioBufferSourceNode::processQuantum(
    const std::vector<std::vector<float>>& /*input*/,
    std::vector<std::vector<float>>& output,
    size_t frameCount, size_t /*startFrame*/) {
  if (!mBuffer.valid() || mBuffer.length == 0) return;
  double rateStep = playbackRate * (static_cast<double>(mBuffer.sampleRate) /
                                    static_cast<double>(mSampleRate));
  for (size_t i = 0; i < frameCount; ++i) {
    if (mCursor >= static_cast<double>(mBuffer.length)) {
      if (loop) {
        mCursor = std::fmod(mCursor, static_cast<double>(mBuffer.length));
      } else {
        break;
      }
    }
    size_t idx0 = static_cast<size_t>(mCursor);
    size_t idx1 = (idx0 + 1 < mBuffer.length) ? (idx0 + 1) : (loop ? 0 : idx0);
    float frac = static_cast<float>(mCursor - static_cast<double>(idx0));
    for (size_t c = 0; c < output.size(); ++c) {
      size_t srcCh = std::min<size_t>(c, mBuffer.channels - 1);
      float v = mBuffer.channelData[srcCh][idx0] * (1.0f - frac) +
                mBuffer.channelData[srcCh][idx1] * frac;
      output[c][i] = v;
    }
    mCursor += rateStep;
  }
}

void GainNode::processQuantum(const std::vector<std::vector<float>>& input,
                              std::vector<std::vector<float>>& output,
                              size_t frameCount, size_t /*startFrame*/) {
  for (size_t c = 0; c < output.size(); ++c) {
    if (c >= input.size()) continue;
    for (size_t i = 0; i < frameCount; ++i) {
      output[c][i] = input[c][i] * gain;
    }
  }
}

BiquadFilterNode::BiquadFilterNode(uint32_t sampleRate, BiquadFilterType t,
                                   double cutoffHz, double q)
    : AudioNode(sampleRate), type(t), frequencyHz(cutoffHz), qFactor(q) {
  updateCoefficients();
}

void BiquadFilterNode::updateCoefficients() {
  double nyquist = static_cast<double>(mSampleRate) * 0.5;
  double fc = std::clamp(frequencyHz, 1.0, nyquist * 0.99);
  double q = std::max(0.001, qFactor);
  double w0 = kTwoPi * fc / static_cast<double>(mSampleRate);
  double cosW0 = std::cos(w0);
  double sinW0 = std::sin(w0);
  double alpha = sinW0 / (2.0 * q);

  double b0 = 1.0, b1 = 0.0, b2 = 0.0;
  double a0 = 1.0, a1 = 0.0, a2 = 0.0;

  switch (type) {
    case BiquadFilterType::LowPass:
      b0 = (1.0 - cosW0) * 0.5;
      b1 = 1.0 - cosW0;
      b2 = (1.0 - cosW0) * 0.5;
      a0 = 1.0 + alpha;
      a1 = -2.0 * cosW0;
      a2 = 1.0 - alpha;
      break;
    case BiquadFilterType::HighPass:
      b0 = (1.0 + cosW0) * 0.5;
      b1 = -(1.0 + cosW0);
      b2 = (1.0 + cosW0) * 0.5;
      a0 = 1.0 + alpha;
      a1 = -2.0 * cosW0;
      a2 = 1.0 - alpha;
      break;
    case BiquadFilterType::BandPass:
      b0 = alpha;
      b1 = 0.0;
      b2 = -alpha;
      a0 = 1.0 + alpha;
      a1 = -2.0 * cosW0;
      a2 = 1.0 - alpha;
      break;
    case BiquadFilterType::Notch:
      b0 = 1.0;
      b1 = -2.0 * cosW0;
      b2 = 1.0;
      a0 = 1.0 + alpha;
      a1 = -2.0 * cosW0;
      a2 = 1.0 - alpha;
      break;
  }

  mB0 = b0 / a0;
  mB1 = b1 / a0;
  mB2 = b2 / a0;
  mA1 = a1 / a0;
  mA2 = a2 / a0;
}

void BiquadFilterNode::processQuantum(const std::vector<std::vector<float>>& input,
                                      std::vector<std::vector<float>>& output,
                                      size_t frameCount, size_t /*startFrame*/) {
  updateCoefficients();
  if (mZ1.size() < output.size()) {
    mZ1.resize(output.size(), 0.0);
    mZ2.resize(output.size(), 0.0);
  }
  for (size_t c = 0; c < output.size(); ++c) {
    if (c >= input.size()) continue;
    double z1 = mZ1[c];
    double z2 = mZ2[c];
    for (size_t i = 0; i < frameCount; ++i) {
      double x = input[c][i];
      double y = mB0 * x + z1;
      z1 = mB1 * x - mA1 * y + z2;
      z2 = mB2 * x - mA2 * y;
      output[c][i] = static_cast<float>(y);
    }
    mZ1[c] = z1;
    mZ2[c] = z2;
  }
}

DelayNode::DelayNode(uint32_t sampleRate, double delaySec, double maxDelaySec)
    : AudioNode(sampleRate), delaySeconds(delaySec) {
  size_t maxFrames = std::max<size_t>(
      1, static_cast<size_t>(std::ceil(std::max(maxDelaySec, delaySec) * sampleRate)) + 1);
  mRing.assign(2, std::vector<float>(maxFrames, 0.0f));
}

void DelayNode::processQuantum(const std::vector<std::vector<float>>& input,
                               std::vector<std::vector<float>>& output,
                               size_t frameCount, size_t /*startFrame*/) {
  if (mRing.size() < output.size()) {
    mRing.resize(output.size(), std::vector<float>(mRing[0].size(), 0.0f));
  }
  size_t ringSize = mRing[0].size();
  size_t delaySamples = std::min<size_t>(
      ringSize - 1,
      static_cast<size_t>(std::max(0.0, delaySeconds) * static_cast<double>(mSampleRate)));

  for (size_t i = 0; i < frameCount; ++i) {
    size_t readIdx = (mWriteIdx + ringSize - delaySamples) % ringSize;
    for (size_t c = 0; c < output.size(); ++c) {
      float inVal = (c < input.size()) ? input[c][i] : 0.0f;
      mRing[c][mWriteIdx] = inVal;
      output[c][i] = mRing[c][readIdx];
    }
    mWriteIdx = (mWriteIdx + 1) % ringSize;
  }
}

void StereoPannerNode::processQuantum(const std::vector<std::vector<float>>& input,
                                      std::vector<std::vector<float>>& output,
                                      size_t frameCount, size_t /*startFrame*/) {
  // Equal-power panning (W3C Web Audio §2.34)
  float p = std::clamp(pan, -1.0f, 1.0f);
  float x = (p + 1.0f) * 0.5f;
  float gainL = std::cos(x * static_cast<float>(kPi * 0.5));
  float gainR = std::sin(x * static_cast<float>(kPi * 0.5));

  if (output.size() >= 2 && !input.empty()) {
    const auto& inL = input[0];
    const auto& inR = (input.size() >= 2) ? input[1] : input[0];
    for (size_t i = 0; i < frameCount; ++i) {
      float mono = 0.5f * (inL[i] + inR[i]);
      output[0][i] = mono * gainL;
      output[1][i] = mono * gainR;
    }
  } else if (!output.empty() && !input.empty()) {
    for (size_t i = 0; i < frameCount; ++i) output[0][i] = input[0][i];
  }
}

void DynamicsCompressorNode::processQuantum(
    const std::vector<std::vector<float>>& input,
    std::vector<std::vector<float>>& output,
    size_t frameCount, size_t /*startFrame*/) {
  if (input.empty() || output.empty()) return;
  float sr = static_cast<float>(std::max<uint32_t>(1, mSampleRate));
  float atkCoef = std::exp(-1.0f / std::max(1.0f, std::max(0.0001f, attackSec) * sr));
  float relCoef = std::exp(-1.0f / std::max(1.0f, std::max(0.0001f, releaseSec) * sr));
  float r = std::max(1.0f, ratio);
  float halfKnee = std::max(0.0f, kneeDb) * 0.5f;

  float lastRed = 0.0f;
  for (size_t i = 0; i < frameCount; ++i) {
    // Пиковый детектор по всем каналам (linked stereo)
    float peak = 0.0f;
    for (size_t c = 0; c < input.size(); ++c) {
      peak = std::max(peak, std::fabs(input[c][i]));
    }
    float levelDb = (peak > 1e-6f) ? (20.0f * std::log10(peak)) : -120.0f;
    if (levelDb > mEnvDb) {
      mEnvDb = atkCoef * mEnvDb + (1.0f - atkCoef) * levelDb;
    } else {
      mEnvDb = relCoef * mEnvDb + (1.0f - relCoef) * levelDb;
    }

    // Soft-knee кривая сжатия (W3C Web Audio DynamicsCompressorNode)
    float overDb = mEnvDb - thresholdDb;
    float gainDb = 0.0f;
    if (halfKnee > 0.0f && overDb > -halfKnee && overDb < halfKnee) {
      float x = overDb + halfKnee;
      gainDb = (1.0f / r - 1.0f) * (x * x) / (4.0f * halfKnee);
    } else if (overDb >= halfKnee) {
      gainDb = (thresholdDb + overDb / r) - mEnvDb;
    }
    lastRed = gainDb;
    float linGain = std::pow(10.0f, gainDb / 20.0f);
    for (size_t c = 0; c < output.size(); ++c) {
      float s = (c < input.size()) ? input[c][i] : input[0][i];
      output[c][i] = s * linGain;
    }
  }
  mLastReductionDb = lastRed;
}

AnalyserNode::AnalyserNode(uint32_t sampleRate, size_t fftSize)
    : AudioNode(sampleRate),
      mFftSize(std::clamp(NextPowerOfTwo(fftSize), size_t{32}, size_t{32768})),
      mLastSamples(mFftSize, 0.0f) {}

void AnalyserNode::processQuantum(const std::vector<std::vector<float>>& input,
                                  std::vector<std::vector<float>>& output,
                                  size_t frameCount, size_t /*startFrame*/) {
  output = input;
  if (input.empty()) return;
  // Сдвигаем кольцевое окно последних mFftSize сэмплов (downmix в моно)
  if (frameCount >= mFftSize) {
    size_t offset = frameCount - mFftSize;
    for (size_t i = 0; i < mFftSize; ++i) {
      float s = 0.0f;
      for (const auto& ch : input) s += ch[offset + i];
      mLastSamples[i] = s / static_cast<float>(input.size());
    }
  } else {
    std::rotate(mLastSamples.begin(),
                mLastSamples.begin() + static_cast<ptrdiff_t>(frameCount),
                mLastSamples.end());
    size_t base = mFftSize - frameCount;
    for (size_t i = 0; i < frameCount; ++i) {
      float s = 0.0f;
      for (const auto& ch : input) s += ch[i];
      mLastSamples[base + i] = s / static_cast<float>(input.size());
    }
  }
}

std::vector<float> AnalyserNode::getFloatFrequencyData() const {
  return ComputeMagnitudeSpectrumDb(mLastSamples, mFftSize);
}

void AudioDestinationNode::processQuantum(
    const std::vector<std::vector<float>>& input,
    std::vector<std::vector<float>>& output,
    size_t frameCount, size_t /*startFrame*/) {
  for (size_t c = 0; c < output.size() && c < input.size(); ++c) {
    for (size_t i = 0; i < frameCount; ++i) output[c][i] = input[c][i];
  }
}

//-----------------------------------------------------------------------------
// OfflineAudioContext
//-----------------------------------------------------------------------------

OfflineAudioContext::OfflineAudioContext(uint32_t channels, size_t length,
                                         uint32_t sampleRate)
    : mChannels(std::max<uint32_t>(1, channels)),
      mLength(length),
      mSampleRate(sampleRate > 0 ? sampleRate : 44100),
      mDest(std::make_unique<AudioDestinationNode>(mSampleRate)) {}

OscillatorNode* OfflineAudioContext::createOscillator(OscillatorType type,
                                                      double freqHz) {
  auto n = std::make_unique<OscillatorNode>(mSampleRate, type, freqHz);
  auto* raw = n.get();
  mNodes.push_back(std::move(n));
  return raw;
}

AudioBufferSourceNode* OfflineAudioContext::createBufferSource(AudioBuffer buf) {
  auto n = std::make_unique<AudioBufferSourceNode>(mSampleRate, std::move(buf));
  auto* raw = n.get();
  mNodes.push_back(std::move(n));
  return raw;
}

GainNode* OfflineAudioContext::createGain(float gain) {
  auto n = std::make_unique<GainNode>(mSampleRate, gain);
  auto* raw = n.get();
  mNodes.push_back(std::move(n));
  return raw;
}

BiquadFilterNode* OfflineAudioContext::createBiquadFilter(BiquadFilterType type,
                                                          double cutoffHz,
                                                          double q) {
  auto n = std::make_unique<BiquadFilterNode>(mSampleRate, type, cutoffHz, q);
  auto* raw = n.get();
  mNodes.push_back(std::move(n));
  return raw;
}

DelayNode* OfflineAudioContext::createDelay(double delaySeconds,
                                            double maxDelaySeconds) {
  auto n = std::make_unique<DelayNode>(mSampleRate, delaySeconds, maxDelaySeconds);
  auto* raw = n.get();
  mNodes.push_back(std::move(n));
  return raw;
}

StereoPannerNode* OfflineAudioContext::createStereoPanner(float pan) {
  auto n = std::make_unique<StereoPannerNode>(mSampleRate, pan);
  auto* raw = n.get();
  mNodes.push_back(std::move(n));
  return raw;
}

DynamicsCompressorNode* OfflineAudioContext::createDynamicsCompressor(
    float thresholdDb, float kneeDb, float ratio,
    float attackSec, float releaseSec) {
  auto n = std::make_unique<DynamicsCompressorNode>(
      mSampleRate, thresholdDb, kneeDb, ratio, attackSec, releaseSec);
  auto* raw = n.get();
  mNodes.push_back(std::move(n));
  return raw;
}

AnalyserNode* OfflineAudioContext::createAnalyser(size_t fftSize) {
  auto n = std::make_unique<AnalyserNode>(mSampleRate, fftSize);
  auto* raw = n.get();
  mNodes.push_back(std::move(n));
  return raw;
}

void OfflineAudioContext::RenderNode(AudioNode* node, size_t frameCount,
                                     size_t startFrame,
                                     std::vector<std::vector<float>>& outBuf) {
  std::vector<std::vector<float>> mixedInput(mChannels,
                                             std::vector<float>(frameCount, 0.0f));
  for (AudioNode* src : node->inputs()) {
    std::vector<std::vector<float>> srcOut(mChannels,
                                           std::vector<float>(frameCount, 0.0f));
    RenderNode(src, frameCount, startFrame, srcOut);
    for (uint32_t c = 0; c < mChannels; ++c) {
      for (size_t i = 0; i < frameCount; ++i) {
        mixedInput[c][i] += srcOut[c][i];
      }
    }
  }
  node->processQuantum(mixedInput, outBuf, frameCount, startFrame);
}

AudioBuffer OfflineAudioContext::startRendering() {
  AudioBuffer result = AudioBuffer::create(mChannels, mLength, mSampleRate);
  size_t pos = 0;
  while (pos < mLength) {
    size_t chunk = std::min<size_t>(kRenderQuantumFrames, mLength - pos);
    std::vector<std::vector<float>> outBuf(mChannels, std::vector<float>(chunk, 0.0f));
    RenderNode(mDest.get(), chunk, pos, outBuf);
    for (uint32_t c = 0; c < mChannels; ++c) {
      std::copy(outBuf[c].begin(), outBuf[c].end(),
                result.channelData[c].begin() + static_cast<ptrdiff_t>(pos));
    }
    pos += chunk;
  }
  return result;
}

//-----------------------------------------------------------------------------
// TimeRanges & MediaPlaybackController (MSE + HTMLMediaElement)
//-----------------------------------------------------------------------------

void TimeRanges::add(double start, double end) {
  if (end <= start) return;
  mRanges.push_back({start, end});
  std::sort(mRanges.begin(), mRanges.end(), [](const TimeRange& a, const TimeRange& b) {
    return a.start < b.start;
  });
  std::vector<TimeRange> merged;
  for (const auto& r : mRanges) {
    if (merged.empty() || r.start > merged.back().end + 1e-6) {
      merged.push_back(r);
    } else {
      merged.back().end = std::max(merged.back().end, r.end);
    }
  }
  mRanges = std::move(merged);
}

void TimeRanges::remove(double start, double end) {
  if (end <= start) return;
  std::vector<TimeRange> next;
  for (const auto& r : mRanges) {
    if (r.end <= start || r.start >= end) {
      next.push_back(r);
    } else {
      if (r.start < start) next.push_back({r.start, start});
      if (r.end > end) next.push_back({end, r.end});
    }
  }
  mRanges = std::move(next);
}

bool TimeRanges::contains(double timeSec) const noexcept {
  for (const auto& r : mRanges) {
    if (timeSec >= r.start - 1e-6 && timeSec <= r.end + 1e-6) return true;
  }
  return false;
}

void MediaPlaybackController::appendMediaSegment(double startSec, double endSec,
                                                 size_t byteSize) {
  mBuffered.add(startSec, endSec);
  mTotalBytes += byteSize;
  if (endSec > mDuration) mDuration = endSec;
}

void MediaPlaybackController::removeBufferedRange(double startSec, double endSec) {
  mBuffered.remove(startSec, endSec);
}

void MediaPlaybackController::setDuration(double durationSec) {
  mDuration = std::max(0.0, durationSec);
}

void MediaPlaybackController::play() {
  if (mEnded && mDuration > 0.0) mCurrentTime = 0.0;
  mPaused = false;
  mEnded = false;
}

void MediaPlaybackController::pause() { mPaused = true; }

bool MediaPlaybackController::seek(double targetSec) {
  if (mDuration <= 0.0) return false;
  mCurrentTime = std::clamp(targetSec, 0.0, mDuration);
  mEnded = (mCurrentTime >= mDuration);
  return true;
}

void MediaPlaybackController::advanceWallClock(double deltaSec) {
  if (mPaused || mEnded || deltaSec <= 0.0) return;
  if (readyState() < MediaReadyState::HaveCurrentData) return;
  mCurrentTime += deltaSec * playbackRate;
  if (mDuration > 0.0 && mCurrentTime >= mDuration) {
    if (loop) {
      mCurrentTime = std::fmod(mCurrentTime, mDuration);
    } else {
      mCurrentTime = mDuration;
      mEnded = true;
      mPaused = true;
    }
  }
}

MediaReadyState MediaPlaybackController::readyState() const noexcept {
  if (mDuration <= 0.0 && mBuffered.length() == 0) return MediaReadyState::HaveNothing;
  if (!mBuffered.contains(mCurrentTime)) return MediaReadyState::HaveMetadata;
  // Проверяем запас буфера вперёд от mCurrentTime
  for (const auto& r : mBuffered.ranges()) {
    if (mCurrentTime >= r.start - 1e-6 && mCurrentTime <= r.end + 1e-6) {
      double ahead = r.end - mCurrentTime;
      if (ahead >= 2.0 || r.end >= mDuration - 1e-6) return MediaReadyState::HaveEnoughData;
      if (ahead >= 0.25) return MediaReadyState::HaveFutureData;
      return MediaReadyState::HaveCurrentData;
    }
  }
  return MediaReadyState::HaveMetadata;
}

}  // namespace media
