/* MPL 2.0 - webrender/renderer
 *
 * Конвейер WebRender (архитектурный перевод gfx/wr/webrender/src/):
 *   - ResourceStore (хранилище RGBA8-изображений и текстур)
 *   - PictureCache (тайловое кэширование 256x256 с детекцией грязных тайлов)
 *   - HitTester (обратный проход дисплей-листа с учётом клипов и скролла)
 *   - Renderer (выполнение дисплей-листов поверх SWGL с offscreen-слоями
 *     для opacity, filter, mix-blend-mode и 2D/3D-трансформаций)
 */
#pragma once

#include <cstdint>
#include <memory>
#include <unordered_map>
#include <vector>

#include "webrender/swgl.hpp"
#include "webrender/webrender_api.hpp"

namespace webrender {

struct ImageResource {
  int width{0};
  int height{0};
  std::vector<uint8_t> rgba;
};

class ResourceStore {
 public:
  ImageKey addImage(int width, int height, std::vector<uint8_t> rgba);
  bool updateImage(ImageKey key, int width, int height, std::vector<uint8_t> rgba);
  void deleteImage(ImageKey key);
  const ImageResource* getImage(ImageKey key) const noexcept;

 private:
  uint64_t mNextId{1};
  std::unordered_map<uint64_t, ImageResource> mImages;
};

// Тайловый кэш PictureCache (аналог gfx/wr/webrender/src/picture.rs).
struct PictureCacheStats {
  uint32_t totalTiles{0};
  uint32_t dirtyTiles{0};
  uint32_t cachedTiles{0};
};

class PictureCache {
 public:
  static constexpr int kTileSize = 256;

  void reset();
  PictureCacheStats updateAndMeasure(int viewportW, int viewportH,
                                     const BuiltDisplayList& dl);
  const PictureCacheStats& lastStats() const noexcept { return mLastStats; }

 private:
  struct TileKey {
    int tx{0};
    int ty{0};
    bool operator==(const TileKey& o) const noexcept {
      return tx == o.tx && ty == o.ty;
    }
  };
  struct TileHash {
    size_t operator()(const TileKey& k) const noexcept {
      return (static_cast<size_t>(k.tx) << 16) ^ static_cast<size_t>(k.ty);
    }
  };
  std::unordered_map<TileKey, uint64_t, TileHash> mTileHashes;
  PictureCacheStats mLastStats{};
};

struct HitTestItem {
  uint64_t tag{0};
  LayoutPoint pointInViewport;
  LayoutRect itemBounds;
};

struct HitTestResult {
  std::vector<HitTestItem> items;
  bool empty() const noexcept { return items.empty(); }
};

struct RenderStats {
  uint32_t itemsRendered{0};
  uint32_t offscreenLayers{0};
  PictureCacheStats pictureCache{};
};

class Renderer {
 public:
  Renderer() = default;

  ResourceStore& resources() noexcept { return mResources; }
  const ResourceStore& resources() const noexcept { return mResources; }

  // Рендеринг дисплей-листа в целевой Framebuffer (RGBA8).
  RenderStats render(const BuiltDisplayList& displayList,
                     swgl::Framebuffer& target,
                     ColorF clearColor = ColorF::white());

  // Пространственный хит-тест (возвращает все попадания сверху вниз).
  HitTestResult hitTest(const BuiltDisplayList& displayList,
                        LayoutPoint point) const;

  void resetPictureCache() { mPictureCache.reset(); }

 private:
  ResourceStore mResources;
  PictureCache mPictureCache;
};

}  // namespace webrender
