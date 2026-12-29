/* MPL 2.0 - webrender/pdf_export
 *
 * Векторный экспорт дисплей-листа WebRender в PDF 1.4
 * (аналог layout/printing/ и gfx/cairo/cairo-pdf):
 *   - постраничное разбиение длинного содержимого по высоте страницы
 *   - отрисовка прямоугольников (включая скруглённые углы через кривые Безье),
 *     рамок (solid/dashed/dotted/double), теней, градиентов, текста и изображений
 *   - поддержка клипов и стеков трансформации с балансом q/Q
 *   - опциональное сжатие потоков /FlateDecode через zlib
 */
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "webrender/renderer.hpp"
#include "webrender/webrender_api.hpp"

namespace webrender::pdf {

struct PdfPageOptions {
  float pageWidthPt{595.28f};    // A4 по умолчанию (72 pt/inch)
  float pageHeightPt{841.89f};
  float marginPt{24.0f};
  float cssPxToPt{0.75f};        // 96 CSS px = 72 pt
  std::string title;
  std::string creator{"Firefox-CPP 130.0"};
  bool compressStreams{true};    // сжатие /FlateDecode через zlib
};

struct PdfExportResult {
  bool ok{false};
  size_t pageCount{0};
  size_t imageCount{0};
  std::vector<uint8_t> bytes;
  std::string error;
};

// Экспорт BuiltDisplayList в байты PDF 1.4.
PdfExportResult ExportDisplayListToPdf(const BuiltDisplayList& dl,
                                       const ResourceStore& resources,
                                       const PdfPageOptions& opts = {});

// Экспорт BuiltDisplayList в файл PDF 1.4.
bool ExportDisplayListToPdfFile(const std::string& path,
                                const BuiltDisplayList& dl,
                                const ResourceStore& resources,
                                const PdfPageOptions& opts = {},
                                size_t* outPageCount = nullptr);

}  // namespace webrender::pdf
