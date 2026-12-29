/* MPL 2.0 - style/values/animated/transform & style/animation
 *
 * Анимации, 4×4 матрицы CSS Transforms Level 2 и функции плавности
 * CSS Easing Functions Level 1 (cubic-bezier, steps, linear)
 * (перевод servo/components/style/values/animated/transform.rs и easing.rs).
 */
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

namespace style::values::animated {

using Matrix4 = std::array<float, 16>;

struct ComputedTransformOp {
  // Хранение построчно (row-major): перевод в m[3], m[7], m[11].
  Matrix4 m{
      1, 0, 0, 0,
      0, 1, 0, 0,
      0, 0, 1, 0,
      0, 0, 0, 1,
  };

  static constexpr ComputedTransformOp identity() noexcept {
    return ComputedTransformOp{};
  }

  static constexpr ComputedTransformOp translate(float tx, float ty,
                                                 float tz = 0.0f) noexcept {
    ComputedTransformOp op;
    op.m[3] = tx;
    op.m[7] = ty;
    op.m[11] = tz;
    return op;
  }

  static constexpr ComputedTransformOp scale(float sx, float sy,
                                             float sz = 1.0f) noexcept {
    ComputedTransformOp op;
    op.m[0] = sx;
    op.m[5] = sy;
    op.m[10] = sz;
    return op;
  }

  static ComputedTransformOp rotate_z(float radians) noexcept {
    ComputedTransformOp op;
    float c = std::cos(radians);
    float s = std::sin(radians);
    op.m[0] = c;
    op.m[1] = -s;
    op.m[4] = s;
    op.m[5] = c;
    return op;
  }

  static ComputedTransformOp skew(float radX, float radY) noexcept {
    ComputedTransformOp op;
    op.m[1] = std::tan(radX);
    op.m[4] = std::tan(radY);
    return op;
  }

  static constexpr ComputedTransformOp matrix2d(float a, float b, float c,
                                                float d, float e,
                                                float f) noexcept {
    ComputedTransformOp op;
    op.m[0] = a;
    op.m[1] = c;
    op.m[3] = e;
    op.m[4] = b;
    op.m[5] = d;
    op.m[7] = f;
    return op;
  }
};

struct MatrixDecomposed {
  std::array<float, 3> translate{0.0f, 0.0f, 0.0f};
  std::array<float, 3> scale{1.0f, 1.0f, 1.0f};
  std::array<float, 3> skew{0.0f, 0.0f, 0.0f};
  std::array<float, 4> perspective{0.0f, 0.0f, 0.0f, 1.0f};
  std::array<float, 4> quaternion{0.0f, 0.0f, 0.0f, 1.0f};
};

inline Matrix4 multiply_matrices(const Matrix4& a, const Matrix4& b) noexcept {
  Matrix4 r{};
  for (int row = 0; row < 4; ++row) {
    for (int col = 0; col < 4; ++col) {
      float sum = 0.0f;
      for (int k = 0; k < 4; ++k) {
        sum += a[static_cast<size_t>(row * 4 + k)] *
               b[static_cast<size_t>(k * 4 + col)];
      }
      r[static_cast<size_t>(row * 4 + col)] = sum;
    }
  }
  return r;
}

inline MatrixDecomposed decompose_matrix(const Matrix4& m) noexcept {
  MatrixDecomposed d;
  d.translate = {m[3], m[7], m[11]};
  float sx = std::sqrt(m[0] * m[0] + m[4] * m[4] + m[8] * m[8]);
  float sy = std::sqrt(m[1] * m[1] + m[5] * m[5] + m[9] * m[9]);
  float sz = std::sqrt(m[2] * m[2] + m[6] * m[6] + m[10] * m[10]);
  d.scale = {sx > 1e-6f ? sx : 1.0f, sy > 1e-6f ? sy : 1.0f,
             sz > 1e-6f ? sz : 1.0f};
  d.perspective = {m[12], m[13], m[14], m[15]};
  return d;
}

inline ComputedTransformOp interpolate_translate(const ComputedTransformOp& a,
                                                 const ComputedTransformOp& b,
                                                 float progress) noexcept {
  return ComputedTransformOp::translate(
      a.m[3] + (b.m[3] - a.m[3]) * progress,
      a.m[7] + (b.m[7] - a.m[7]) * progress,
      a.m[11] + (b.m[11] - a.m[11]) * progress);
}

}  // namespace style::values::animated

namespace style {
using values::animated::decompose_matrix;
using values::animated::multiply_matrices;
}  // namespace style

namespace style::animation {

enum class EasingKind : uint8_t {
  Linear = 0,
  CubicBezier,
  Steps,
};

struct ComputedEasing {
  EasingKind kind{EasingKind::Linear};
  float x1{0.0f}, y1{0.0f}, x2{1.0f}, y2{1.0f};
  int32_t steps{1};
  bool jump_start{false};

  static constexpr ComputedEasing linear() noexcept { return {}; }
  static constexpr ComputedEasing ease() noexcept {
    return {EasingKind::CubicBezier, 0.25f, 0.1f, 0.25f, 1.0f, 1, false};
  }
  static constexpr ComputedEasing ease_in() noexcept {
    return {EasingKind::CubicBezier, 0.42f, 0.0f, 1.0f, 1.0f, 1, false};
  }
  static constexpr ComputedEasing ease_out() noexcept {
    return {EasingKind::CubicBezier, 0.0f, 0.0f, 0.58f, 1.0f, 1, false};
  }
  static constexpr ComputedEasing ease_in_out() noexcept {
    return {EasingKind::CubicBezier, 0.42f, 0.0f, 0.58f, 1.0f, 1, false};
  }
  static constexpr ComputedEasing cubic_bezier(float x1_, float y1_,
                                               float x2_, float y2_) noexcept {
    return {EasingKind::CubicBezier, x1_, y1_, x2_, y2_, 1, false};
  }
  static constexpr ComputedEasing step_count(int32_t n,
                                             bool start = false) noexcept {
    return {EasingKind::Steps, 0, 0, 1, 1, n > 0 ? n : 1, start};
  }
};

// Вычисление кривой Безье методом Ньютона + бисекцией (CSS Easing L1 §2.2).
inline float apply_easing(float progress, const ComputedEasing& e) noexcept {
  if (e.kind == EasingKind::Linear) {
    return progress;
  }
  if (e.kind == EasingKind::Steps) {
    float n = static_cast<float>(e.steps > 0 ? e.steps : 1);
    float s = std::floor(progress * n) + (e.jump_start ? 1.0f : 0.0f);
    return std::clamp(s / n, 0.0f, 1.0f);
  }
  if (progress <= 0.0f) return 0.0f;
  if (progress >= 1.0f) return 1.0f;

  auto sampleX = [&](float t) noexcept {
    float u = 1.0f - t;
    return 3.0f * u * u * t * e.x1 + 3.0f * u * t * t * e.x2 + t * t * t;
  };
  auto sampleY = [&](float t) noexcept {
    float u = 1.0f - t;
    return 3.0f * u * u * t * e.y1 + 3.0f * u * t * t * e.y2 + t * t * t;
  };
  auto slopeX = [&](float t) noexcept {
    float u = 1.0f - t;
    return 3.0f * u * u * e.x1 + 6.0f * u * t * (e.x2 - e.x1) +
           3.0f * t * t * (1.0f - e.x2);
  };

  float t = progress;
  for (int i = 0; i < 8; ++i) {
    float err = sampleX(t) - progress;
    if (std::fabs(err) < 1e-6f) break;
    float d = slopeX(t);
    if (std::fabs(d) < 1e-6f) break;
    t = std::clamp(t - err / d, 0.0f, 1.0f);
  }
  // Уточнение бисекцией при необходимости.
  if (std::fabs(sampleX(t) - progress) > 1e-4f) {
    float lo = 0.0f, hi = 1.0f;
    for (int i = 0; i < 16; ++i) {
      float mid = 0.5f * (lo + hi);
      if (sampleX(mid) < progress) lo = mid;
      else hi = mid;
    }
    t = 0.5f * (lo + hi);
  }
  return sampleY(t);
}

}  // namespace style::animation
