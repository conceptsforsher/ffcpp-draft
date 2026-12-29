/* MPL 2.0 - webrender/image_decoder
 *
 * Декодеры растровых и векторных изображений (архитектурный перевод
 * image/decoders/ из Gecko: nsPNGDecoder, nsGIFDecoder2, nsBMPDecoder, SVG):
 *   - PNG (полный декодер: zlib inflate, все 5 фильтров сканирующих строк
 *     None/Sub/Up/Average/Paeth, цветовые типы Gray/RGB/Palette+tRNS/GA/RGBA)
 *   - GIF87a / GIF89a (настоящий LZW-декомпрессор + палитры + прозрачность)
 *   - BMP (24-bit и 32-bit BI_RGB, top-down и bottom-up)
 *   - PPM (P6 binary и P3 ASCII)
 *   - SVG (базовый парсер и растеризатор <svg>, <rect>, <circle>, <ellipse>, <line>)
 *   - Автоопределение формата по магическим байтам и декодирование data: URI
 */
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace webrender::image {

enum class ImageFormat : uint8_t {
  Unknown = 0,
  Png,
  Gif,
  Bmp,
  Ppm,
  Svg,
};

struct DecodedImage {
  ImageFormat format{ImageFormat::Unknown};
  int width{0};
  int height{0};
  std::vector<uint8_t> rgba;  // width * height * 4

  bool valid() const noexcept {
    return width > 0 && height > 0 &&
           rgba.size() == static_cast<size_t>(width) * static_cast<size_t>(height) * 4;
  }
};

// Определение формата по сигнатуре (магическим байтам).
ImageFormat SniffImageFormat(const uint8_t* data, size_t size) noexcept;

// Декодеры конкретных форматов.
std::optional<DecodedImage> DecodePng(const uint8_t* data, size_t size);
std::optional<DecodedImage> DecodeGif(const uint8_t* data, size_t size);
std::optional<DecodedImage> DecodeBmp(const uint8_t* data, size_t size);
std::optional<DecodedImage> DecodePpm(const uint8_t* data, size_t size);
std::optional<DecodedImage> DecodeSvg(std::string_view svgXml,
                                      int defaultW = 128, int defaultH = 128);

// Универсальный декодер (автоопределение формата).
std::optional<DecodedImage> DecodeImage(const uint8_t* data, size_t size);
std::optional<DecodedImage> DecodeImage(std::string_view bytes);

// Декодирование data:image/... URI (base64 или URL-encoded SVG).
std::optional<DecodedImage> DecodeDataUri(std::string_view dataUri);

}  // namespace webrender::image
