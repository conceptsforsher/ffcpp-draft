/* MPL 2.0 - compositor/compositor
 *
 * Композитор, контроллер асинхронной прокрутки и масштабирования APZ,
 * планировщик VSync и буфер обмена кадрами
 * (архитектурный перевод gfx/layers/apz/src/ и gfx/layers/ipc/CompositorBridgeParent).
 */
#pragma once

#include <array>
#include <cstdint>
#include <vector>

#include "layout/layout_engine.hpp"
#include "webrender/renderer.hpp"
#include "webrender/swgl.hpp"
#include "webrender/webrender_api.hpp"

namespace compositor {

//-----------------------------------------------------------------------------
// APZ (Async Pan/Zoom Controller, gfx/layers/apz/src/AsyncPanZoomController.cpp)
//-----------------------------------------------------------------------------

struct ScrollMetrics {
  float viewportWidth{1280.0f};
  float viewportHeight{720.0f};
  float contentWidth{1280.0f};
  float contentHeight{720.0f};
  float minZoom{0.25f};
  float maxZoom{5.0f};
};

class ApzController {
 public:
  void setMetrics(const ScrollMetrics& m) noexcept;
  const ScrollMetrics& metrics() const noexcept { return mMetrics; }

  // Немедленная и инерционная прокрутка (колесо мыши / тачпад / fling).
  void scrollBy(float dx, float dy) noexcept;
  void scrollTo(float x, float y) noexcept;
  void startFling(float velocityX, float velocityY) noexcept;

  // Масштабирование с сохранением фокусной точки (pinch-to-zoom).
  void zoomAt(float focusX, float focusY, float scaleFactor) noexcept;
  void setZoom(float zoom) noexcept;

  // Шаг физики за dtSeconds (затухание инерции и возврат overscroll).
  bool advanceAnimation(float dtSeconds) noexcept;

  webrender::LayoutPoint scrollOffset() const noexcept { return {mScrollX, mScrollY}; }
  webrender::LayoutPoint velocity() const noexcept { return {mVelX, mVelY}; }
  float zoom() const noexcept { return mZoom; }
  bool isAnimating() const noexcept { return mAnimating; }

  float maxScrollX() const noexcept;
  float maxScrollY() const noexcept;

 private:
  void ClampScroll() noexcept;

  ScrollMetrics mMetrics{};
  float mScrollX{0.0f};
  float mScrollY{0.0f};
  float mVelX{0.0f};
  float mVelY{0.0f};
  float mZoom{1.0f};
  bool mAnimating{false};
};

//-----------------------------------------------------------------------------
// Планировщик VSync и трекинг грязных областей (DamageTracker)
//-----------------------------------------------------------------------------

class VsyncScheduler {
 public:
  explicit VsyncScheduler(double refreshHz = 60.0) noexcept
      : mFrameDurationMs(1000.0 / (refreshHz > 1.0 ? refreshHz : 60.0)) {}

  double frameDurationMs() const noexcept { return mFrameDurationMs; }
  uint64_t tick(double nowMs) noexcept;
  uint64_t frameCount() const noexcept { return mFrameCount; }
  double lastVsyncMs() const noexcept { return mLastVsyncMs; }

 private:
  double mFrameDurationMs{16.6667};
  double mLastVsyncMs{0.0};
  uint64_t mFrameCount{0};
};

class DamageTracker {
 public:
  void invalidate(webrender::LayoutRect rect);
  void invalidateAll(int width, int height);
  bool hasDamage() const noexcept { return !mRegions.empty(); }
  webrender::LayoutRect boundingDamage() const noexcept;
  const std::vector<webrender::LayoutRect>& regions() const noexcept { return mRegions; }
  void clear() noexcept { mRegions.clear(); }

 private:
  std::vector<webrender::LayoutRect> mRegions;
};

//-----------------------------------------------------------------------------
// Тройная буферизация (Triple-Buffered Swapchain) и CompositorBridge
//-----------------------------------------------------------------------------

class Swapchain {
 public:
  Swapchain(int width = 1280, int height = 720);
  void resize(int width, int height);

  webrender::swgl::Framebuffer& backBuffer() noexcept {
    return mBuffers[mBackIdx];
  }
  const webrender::swgl::Framebuffer& frontBuffer() const noexcept {
    return mBuffers[mFrontIdx];
  }
  void present() noexcept;

  int width() const noexcept { return mBuffers[0].width(); }
  int height() const noexcept { return mBuffers[0].height(); }
  uint64_t presentCount() const noexcept { return mPresentCount; }

 private:
  std::array<webrender::swgl::Framebuffer, 3> mBuffers;
  size_t mFrontIdx{0};
  size_t mBackIdx{1};
  uint64_t mPresentCount{0};
};

struct CompositeResult {
  uint64_t frameId{0};
  webrender::RenderStats renderStats{};
  webrender::LayoutPoint scrollOffset{};
  float zoom{1.0f};
};

class CompositorBridge {
 public:
  CompositorBridge(int width = 1280, int height = 720);

  void resize(int width, int height);
  ApzController& apz() noexcept { return mApz; }
  const ApzController& apz() const noexcept { return mApz; }
  VsyncScheduler& vsync() noexcept { return mVsync; }
  DamageTracker& damage() noexcept { return mDamage; }
  webrender::Renderer& renderer() noexcept { return mRenderer; }

  // Полный цикл композитинга кадра из PresShell -> WebRender -> Swapchain.
  CompositeResult compositeFrame(const layout::PresShell& shell,
                                 webrender::ColorF clearColor = webrender::ColorF::white());

  const webrender::swgl::Framebuffer& frontBuffer() const noexcept {
    return mSwapchain.frontBuffer();
  }

 private:
  Swapchain mSwapchain;
  ApzController mApz;
  VsyncScheduler mVsync;
  DamageTracker mDamage;
  webrender::Renderer mRenderer;
  uint64_t mEpoch{1};
};

}  // namespace compositor
