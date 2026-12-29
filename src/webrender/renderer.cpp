/* MPL 2.0 - webrender/renderer
 *
 * Реализация ResourceStore, PictureCache, HitTester и конвейера Renderer
 * с поддержкой offscreen stacking contexts, фильтров и режимов смешивания.
 */
#include "webrender/renderer.hpp"

#include <algorithm>
#include <cmath>

namespace webrender {

namespace {

uint64_t Fnv1aMix(uint64_t h, uint64_t val) noexcept {
  h ^= val;
  h *= 1099511628211ULL;
  return h;
}

uint64_t FloatBits(float f) noexcept {
  uint32_t u = 0;
  static_assert(sizeof(float) == sizeof(uint32_t));
  std::copy(reinterpret_cast<const char*>(&f),
            reinterpret_cast<const char*>(&f) + sizeof(f),
            reinterpret_cast<char*>(&u));
  return u;
}

uint64_t HashRect(uint64_t h, const LayoutRect& r) noexcept {
  h = Fnv1aMix(h, FloatBits(r.x));
  h = Fnv1aMix(h, FloatBits(r.y));
  h = Fnv1aMix(h, FloatBits(r.width));
  h = Fnv1aMix(h, FloatBits(r.height));
  return h;
}

uint64_t HashColor(uint64_t h, const ColorF& c) noexcept {
  h = Fnv1aMix(h, FloatBits(c.r));
  h = Fnv1aMix(h, FloatBits(c.g));
  h = Fnv1aMix(h, FloatBits(c.b));
  h = Fnv1aMix(h, FloatBits(c.a));
  return h;
}

bool Intersects(const LayoutRect& a, const LayoutRect& b) noexcept {
  return !a.intersect(b).isEmpty();
}

LayoutRect OffsetRect(LayoutRect r, LayoutPoint off) noexcept {
  r.x += off.x;
  r.y += off.y;
  return r;
}

}  // namespace

//-----------------------------------------------------------------------------
// ResourceStore
//-----------------------------------------------------------------------------

ImageKey ResourceStore::addImage(int width, int height,
                                 std::vector<uint8_t> rgba) {
  ImageKey key{mNextId++};
  mImages[key.id] = {width, height, std::move(rgba)};
  return key;
}

bool ResourceStore::updateImage(ImageKey key, int width, int height,
                                std::vector<uint8_t> rgba) {
  auto it = mImages.find(key.id);
  if (it == mImages.end()) return false;
  it->second = {width, height, std::move(rgba)};
  return true;
}

void ResourceStore::deleteImage(ImageKey key) {
  mImages.erase(key.id);
}

const ImageResource* ResourceStore::getImage(ImageKey key) const noexcept {
  auto it = mImages.find(key.id);
  return it != mImages.end() ? &it->second : nullptr;
}

//-----------------------------------------------------------------------------
// PictureCache (тайловая инвалидация 256x256)
//-----------------------------------------------------------------------------

void PictureCache::reset() {
  mTileHashes.clear();
  mLastStats = {};
}

PictureCacheStats PictureCache::updateAndMeasure(int viewportW, int viewportH,
                                                 const BuiltDisplayList& dl) {
  int cols = std::max(1, (viewportW + kTileSize - 1) / kTileSize);
  int rows = std::max(1, (viewportH + kTileSize - 1) / kTileSize);

  std::unordered_map<TileKey, uint64_t, TileHash> nextHashes;
  PictureCacheStats stats;
  stats.totalTiles = static_cast<uint32_t>(cols * rows);

  for (int ty = 0; ty < rows; ++ty) {
    for (int tx = 0; tx < cols; ++tx) {
      LayoutRect tileRect{
          static_cast<float>(tx * kTileSize),
          static_cast<float>(ty * kTileSize),
          static_cast<float>(kTileSize),
          static_cast<float>(kTileSize),
      };
      uint64_t h = 14695981039346656037ULL;
      LayoutPoint curOffset{0.0f, 0.0f};
      std::vector<LayoutPoint> offStack;

      for (const auto& item : dl.items) {
        if (const auto* sc = std::get_if<PushStackingContextItem>(&item)) {
          offStack.push_back(curOffset);
          curOffset.x += sc->transform.m[3] - sc->scrollOffset.x;
          curOffset.y += sc->transform.m[7] - sc->scrollOffset.y;
          h = Fnv1aMix(h, FloatBits(sc->opacity));
        } else if (std::holds_alternative<PopStackingContextItem>(item)) {
          if (!offStack.empty()) {
            curOffset = offStack.back();
            offStack.pop_back();
          }
        } else if (const auto* r = std::get_if<RectItem>(&item)) {
          LayoutRect b = OffsetRect(r->bounds, curOffset);
          if (Intersects(b, tileRect)) {
            h = HashRect(h, b);
            h = HashColor(h, r->color);
          }
        } else if (const auto* t = std::get_if<TextItem>(&item)) {
          LayoutRect b = OffsetRect(t->bounds, curOffset);
          if (Intersects(b, tileRect)) {
            h = HashRect(h, b);
            h = HashColor(h, t->color);
            for (unsigned char c : t->text) h = Fnv1aMix(h, c);
          }
        } else if (const auto* img = std::get_if<ImageItem>(&item)) {
          LayoutRect b = OffsetRect(img->bounds, curOffset);
          if (Intersects(b, tileRect)) {
            h = HashRect(h, b);
            h = Fnv1aMix(h, img->imageKey.id);
          }
        } else if (const auto* bd = std::get_if<BorderItem>(&item)) {
          LayoutRect b = OffsetRect(bd->bounds, curOffset);
          if (Intersects(b, tileRect)) {
            h = HashRect(h, b);
            h = HashColor(h, bd->top.color);
          }
        }
      }

      TileKey key{tx, ty};
      auto prev = mTileHashes.find(key);
      if (prev != mTileHashes.end() && prev->second == h) {
        ++stats.cachedTiles;
      } else {
        ++stats.dirtyTiles;
      }
      nextHashes[key] = h;
    }
  }

  mTileHashes = std::move(nextHashes);
  mLastStats = stats;
  return stats;
}

//-----------------------------------------------------------------------------
// Renderer
//-----------------------------------------------------------------------------

RenderStats Renderer::render(const BuiltDisplayList& displayList,
                             swgl::Framebuffer& target, ColorF clearColor) {
  target.clear(clearColor);

  RenderStats stats;
  stats.pictureCache = mPictureCache.updateAndMeasure(
      target.width(), target.height(), displayList);

  struct LayerFrame {
    swgl::Framebuffer* fb{nullptr};
    std::unique_ptr<swgl::Framebuffer> ownedOffscreen;
    std::vector<swgl::ClipRegion> clips;
    LayoutPoint offset{0.0f, 0.0f};
    float opacity{1.0f};
    MixBlendMode blendMode{MixBlendMode::Normal};
    std::vector<FilterOp> filters;
    bool isOffscreen{false};
    bool hasAffineTransform{false};
    Transform3D affineTransform{Transform3D::identity()};
    LayoutPoint transformPivot{0.0f, 0.0f};
  };

  std::vector<LayerFrame> layers;
  layers.push_back({&target, nullptr, {}, {0.0f, 0.0f}, 1.0f,
                    MixBlendMode::Normal, {}, false, false,
                    Transform3D::identity(), {0.0f, 0.0f}});

  for (const auto& item : displayList.items) {
    LayerFrame& cur = layers.back();

    if (const auto* sc = std::get_if<PushStackingContextItem>(&item)) {
      const auto& tm = sc->transform.m;
      bool hasNonTrans = (std::fabs(tm[0] - 1.0f) > 1e-4f) ||
                         (std::fabs(tm[1]) > 1e-4f) ||
                         (std::fabs(tm[4]) > 1e-4f) ||
                         (std::fabs(tm[5] - 1.0f) > 1e-4f);
      LayoutPoint nextOff{
          cur.offset.x + (hasNonTrans ? 0.0f : tm[3]) - sc->scrollOffset.x,
          cur.offset.y + (hasNonTrans ? 0.0f : tm[7]) - sc->scrollOffset.y,
      };
      bool needOffscreen = hasNonTrans ||
                           (sc->opacity < 0.999f) ||
                           (sc->blendMode != MixBlendMode::Normal) ||
                           !sc->filters.empty();
      if (needOffscreen) {
        auto off = std::make_unique<swgl::Framebuffer>(target.width(), target.height());
        swgl::Framebuffer* raw = off.get();
        ++stats.offscreenLayers;
        LayoutRect worldBounds = OffsetRect(sc->bounds, {cur.offset.x - sc->scrollOffset.x,
                                                         cur.offset.y - sc->scrollOffset.y});
        LayoutPoint pivot{worldBounds.x + worldBounds.width * 0.5f,
                          worldBounds.y + worldBounds.height * 0.5f};
        // Для аффинного слоя рендерим без внешних клипов (клипы родителя применятся при блиттинге)
        layers.push_back({raw, std::move(off),
                          hasNonTrans ? std::vector<swgl::ClipRegion>{} : cur.clips,
                          nextOff, sc->opacity, sc->blendMode, sc->filters, true,
                          hasNonTrans, sc->transform, pivot});
      } else {
        layers.push_back({cur.fb, nullptr, cur.clips, nextOff, 1.0f,
                          MixBlendMode::Normal, {}, false, false,
                          Transform3D::identity(), {0.0f, 0.0f}});
      }
      continue;
    }

    if (std::holds_alternative<PopStackingContextItem>(item)) {
      if (layers.size() <= 1) continue;
      LayerFrame finished = std::move(layers.back());
      layers.pop_back();
      if (finished.isOffscreen && finished.ownedOffscreen) {
        for (const auto& fop : finished.filters) {
          swgl::ApplyFilterOp(*finished.ownedOffscreen, fop);
        }
        LayerFrame& parent = layers.back();
        if (finished.hasAffineTransform) {
          swgl::BlitTransformedRgba(*parent.fb, *finished.ownedOffscreen,
                                    finished.affineTransform,
                                    finished.transformPivot, finished.opacity,
                                    parent.clips, finished.blendMode);
        } else {
          swgl::BlitRgba(
              *parent.fb,
              {0.0f, 0.0f, static_cast<float>(target.width()),
               static_cast<float>(target.height())},
              finished.ownedOffscreen->data(), finished.ownedOffscreen->width(),
              finished.ownedOffscreen->height(), {}, finished.opacity, {},
              finished.blendMode);
        }
      }
      continue;
    }

    if (const auto* cl = std::get_if<PushClipItem>(&item)) {
      cur.clips.push_back({OffsetRect(cl->clipRect, cur.offset), cl->radius});
      continue;
    }

    if (std::holds_alternative<PopClipItem>(item)) {
      if (!cur.clips.empty()) cur.clips.pop_back();
      continue;
    }

    ++stats.itemsRendered;

    if (const auto* r = std::get_if<RectItem>(&item)) {
      swgl::FillRect(*cur.fb, OffsetRect(r->bounds, cur.offset), r->color,
                     r->radius, cur.clips);
    } else if (const auto* bd = std::get_if<BorderItem>(&item)) {
      BorderItem shifted = *bd;
      shifted.bounds = OffsetRect(shifted.bounds, cur.offset);
      swgl::DrawBorder(*cur.fb, shifted, cur.clips);
    } else if (const auto* sh = std::get_if<BoxShadowItem>(&item)) {
      BoxShadowItem shifted = *sh;
      shifted.boxBounds = OffsetRect(shifted.boxBounds, cur.offset);
      swgl::DrawBoxShadow(*cur.fb, shifted, cur.clips);
    } else if (const auto* lg = std::get_if<LinearGradientItem>(&item)) {
      LinearGradientItem shifted = *lg;
      shifted.bounds = OffsetRect(shifted.bounds, cur.offset);
      swgl::FillLinearGradient(*cur.fb, shifted, cur.clips);
    } else if (const auto* rg = std::get_if<RadialGradientItem>(&item)) {
      RadialGradientItem shifted = *rg;
      shifted.bounds = OffsetRect(shifted.bounds, cur.offset);
      swgl::FillRadialGradient(*cur.fb, shifted, cur.clips);
    } else if (const auto* tx = std::get_if<TextItem>(&item)) {
      TextItem shifted = *tx;
      shifted.bounds = OffsetRect(shifted.bounds, cur.offset);
      shifted.origin.x += cur.offset.x;
      shifted.origin.y += cur.offset.y;
      swgl::DrawText(*cur.fb, shifted, cur.clips);
    } else if (const auto* img = std::get_if<ImageItem>(&item)) {
      if (const auto* res = mResources.getImage(img->imageKey)) {
        swgl::BlitRgba(*cur.fb, OffsetRect(img->bounds, cur.offset),
                       res->rgba.data(), res->width, res->height, img->radius,
                       img->opacity, cur.clips);
      }
    }
  }

  return stats;
}

//-----------------------------------------------------------------------------
// HitTester
//-----------------------------------------------------------------------------

HitTestResult Renderer::hitTest(const BuiltDisplayList& displayList,
                                LayoutPoint point) const {
  struct RecordedHit {
    uint64_t tag;
    LayoutRect rect;
    BorderRadius radius;
    std::vector<swgl::ClipRegion> clips;
  };

  std::vector<RecordedHit> candidates;
  std::vector<swgl::ClipRegion> clips;
  std::vector<LayoutPoint> offStack;
  LayoutPoint offset{0.0f, 0.0f};

  for (const auto& item : displayList.items) {
    if (const auto* sc = std::get_if<PushStackingContextItem>(&item)) {
      offStack.push_back(offset);
      offset.x += sc->transform.m[3] - sc->scrollOffset.x;
      offset.y += sc->transform.m[7] - sc->scrollOffset.y;
    } else if (std::holds_alternative<PopStackingContextItem>(item)) {
      if (!offStack.empty()) {
        offset = offStack.back();
        offStack.pop_back();
      }
    } else if (const auto* cl = std::get_if<PushClipItem>(&item)) {
      clips.push_back({OffsetRect(cl->clipRect, offset), cl->radius});
    } else if (std::holds_alternative<PopClipItem>(item)) {
      if (!clips.empty()) clips.pop_back();
    } else if (const auto* r = std::get_if<RectItem>(&item)) {
      if (r->hitTag != 0) {
        candidates.push_back(
            {r->hitTag, OffsetRect(r->bounds, offset), r->radius, clips});
      }
    } else if (const auto* tx = std::get_if<TextItem>(&item)) {
      if (tx->hitTag != 0) {
        candidates.push_back(
            {tx->hitTag, OffsetRect(tx->bounds, offset), {}, clips});
      }
    } else if (const auto* img = std::get_if<ImageItem>(&item)) {
      if (img->hitTag != 0) {
        candidates.push_back(
            {img->hitTag, OffsetRect(img->bounds, offset), img->radius, clips});
      }
    }
  }

  // Возвращаем попадания сверху вниз (обратный порядок отрисовки).
  HitTestResult result;
  for (size_t i = candidates.size(); i > 0; --i) {
    const auto& c = candidates[i - 1];
    if (!c.rect.contains(point.x, point.y)) continue;
    if (!c.radius.isZero() &&
        swgl::RoundedRectSdf(point.x, point.y, c.rect, c.radius) > 0.0f) {
      continue;
    }
    if (swgl::EvaluateClipCoverage(point.x, point.y, c.clips) <= 0.01f) {
      continue;
    }
    result.items.push_back({c.tag, point, c.rect});
  }
  return result;
}

}  // namespace webrender
