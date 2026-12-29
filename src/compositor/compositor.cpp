/* MPL 2.0 - compositor/compositor
 *
 * Реализация APZ, VSync, DamageTracker, Swapchain и CompositorBridge.
 */
#include "compositor/compositor.hpp"

#include <algorithm>
#include <cmath>

namespace compositor {

//-----------------------------------------------------------------------------
// ApzController
//-----------------------------------------------------------------------------

void ApzController::setMetrics(const ScrollMetrics& m) noexcept {
  mMetrics = m;
  ClampScroll();
}

float ApzController::maxScrollX() const noexcept {
  return std::max(0.0f, mMetrics.contentWidth * mZoom - mMetrics.viewportWidth);
}

float ApzController::maxScrollY() const noexcept {
  return std::max(0.0f, mMetrics.contentHeight * mZoom - mMetrics.viewportHeight);
}

void ApzController::ClampScroll() noexcept {
  mScrollX = std::clamp(mScrollX, 0.0f, maxScrollX());
  mScrollY = std::clamp(mScrollY, 0.0f, maxScrollY());
}

void ApzController::scrollBy(float dx, float dy) noexcept {
  mScrollX += dx;
  mScrollY += dy;
  ClampScroll();
}

void ApzController::scrollTo(float x, float y) noexcept {
  mScrollX = x;
  mScrollY = y;
  mVelX = 0.0f;
  mVelY = 0.0f;
  mAnimating = false;
  ClampScroll();
}

void ApzController::startFling(float velocityX, float velocityY) noexcept {
  mVelX = velocityX;
  mVelY = velocityY;
  mAnimating = (std::hypot(mVelX, mVelY) > 5.0f);
}

void ApzController::zoomAt(float focusX, float focusY,
                           float scaleFactor) noexcept {
  if (scaleFactor <= 0.0f) return;
  float oldZoom = mZoom;
  float newZoom = std::clamp(mZoom * scaleFactor, mMetrics.minZoom, mMetrics.maxZoom);
  float ratio = newZoom / oldZoom;
  mZoom = newZoom;
  // Сохраняем контентную точку под курсором/пальцами неподвижной на экране.
  mScrollX = (mScrollX + focusX) * ratio - focusX;
  mScrollY = (mScrollY + focusY) * ratio - focusY;
  ClampScroll();
}

void ApzController::setZoom(float zoom) noexcept {
  mZoom = std::clamp(zoom, mMetrics.minZoom, mMetrics.maxZoom);
  ClampScroll();
}

bool ApzController::advanceAnimation(float dtSeconds) noexcept {
  if (!mAnimating || dtSeconds <= 0.0f) return false;
  // Экспоненциальное затухание инерции (как Friction в APZ Gecko)
  constexpr float kFriction = 4.5f;
  float decay = std::exp(-kFriction * dtSeconds);
  float dx = mVelX * dtSeconds;
  float dy = mVelY * dtSeconds;
  float prevX = mScrollX;
  float prevY = mScrollY;
  scrollBy(dx, dy);
  mVelX *= decay;
  mVelY *= decay;

  // Останавливаем инерцию при упоре в край или малую скорость
  if (std::fabs(mScrollX - prevX) < 1e-4f) mVelX = 0.0f;
  if (std::fabs(mScrollY - prevY) < 1e-4f) mVelY = 0.0f;
  if (std::hypot(mVelX, mVelY) < 5.0f) {
    mVelX = 0.0f;
    mVelY = 0.0f;
    mAnimating = false;
  }
  return mAnimating;
}

//-----------------------------------------------------------------------------
// VsyncScheduler & DamageTracker
//-----------------------------------------------------------------------------

uint64_t VsyncScheduler::tick(double nowMs) noexcept {
  if (mFrameCount == 0 || nowMs - mLastVsyncMs >= mFrameDurationMs * 0.95) {
    mLastVsyncMs = nowMs;
    ++mFrameCount;
  }
  return mFrameCount;
}

void DamageTracker::invalidate(webrender::LayoutRect rect) {
  if (!rect.isEmpty()) mRegions.push_back(rect);
}

void DamageTracker::invalidateAll(int width, int height) {
  mRegions.clear();
  mRegions.push_back({0.0f, 0.0f, static_cast<float>(width),
                      static_cast<float>(height)});
}

webrender::LayoutRect DamageTracker::boundingDamage() const noexcept {
  if (mRegions.empty()) return {0, 0, 0, 0};
  float minX = mRegions[0].x;
  float minY = mRegions[0].y;
  float maxX = mRegions[0].right();
  float maxY = mRegions[0].bottom();
  for (size_t i = 1; i < mRegions.size(); ++i) {
    minX = std::min(minX, mRegions[i].x);
    minY = std::min(minY, mRegions[i].y);
    maxX = std::max(maxX, mRegions[i].right());
    maxY = std::max(maxY, mRegions[i].bottom());
  }
  return {minX, minY, maxX - minX, maxY - minY};
}

//-----------------------------------------------------------------------------
// Swapchain & CompositorBridge
//-----------------------------------------------------------------------------

Swapchain::Swapchain(int width, int height)
    : mBuffers{webrender::swgl::Framebuffer(width, height),
               webrender::swgl::Framebuffer(width, height),
               webrender::swgl::Framebuffer(width, height)} {}

void Swapchain::resize(int width, int height) {
  for (auto& fb : mBuffers) fb.resize(width, height);
}

void Swapchain::present() noexcept {
  mFrontIdx = mBackIdx;
  mBackIdx = (mBackIdx + 1) % mBuffers.size();
  ++mPresentCount;
}

CompositorBridge::CompositorBridge(int width, int height)
    : mSwapchain(width, height) {
  mDamage.invalidateAll(width, height);
}

void CompositorBridge::resize(int width, int height) {
  mSwapchain.resize(width, height);
  auto m = mApz.metrics();
  m.viewportWidth = static_cast<float>(width);
  m.viewportHeight = static_cast<float>(height);
  mApz.setMetrics(m);
  mRenderer.resetPictureCache();
  mDamage.invalidateAll(width, height);
}

CompositeResult CompositorBridge::compositeFrame(
    const layout::PresShell& shell, webrender::ColorF clearColor) {
  ScrollMetrics sm = mApz.metrics();
  sm.viewportWidth = static_cast<float>(mSwapchain.width());
  sm.viewportHeight = static_cast<float>(mSwapchain.height());
  sm.contentWidth = std::max(sm.viewportWidth, shell.viewportWidth());
  sm.contentHeight = std::max(sm.viewportHeight, shell.contentHeight());
  mApz.setMetrics(sm);

  auto dl = shell.buildDisplayList(mRenderer.resources(), mApz.scrollOffset(),
                                   mEpoch++);
  CompositeResult res;
  res.frameId = mEpoch - 1;
  res.scrollOffset = mApz.scrollOffset();
  res.zoom = mApz.zoom();
  res.renderStats = mRenderer.render(dl, mSwapchain.backBuffer(), clearColor);
  mSwapchain.present();
  mDamage.clear();
  return res;
}

}  // namespace compositor
