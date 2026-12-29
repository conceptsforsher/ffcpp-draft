/* MPL 2.0 - chrome/reader_and_find
 *
 * Поиск по странице и режим чтения Firefox Reader View
 * (архитектурный перевод toolkit/components/find/nsFind.cpp и
 * toolkit/components/reader/Readability.js):
 *   - FindInPageController: поиск совпадений по текстовым узлам DOM,
 *     учёт регистра, границ слов, переноса по кругу (wrapAround),
 *     сниппеты контекста и привязка к геометрии PresShell
 *   - ReaderModeExtractor: извлечение метаданных, отсев неконтентных
 *     блоков, скоринг кандидатов Readability, санитизация cleanHtml,
 *     подсчёт слов/времени чтения и генерация about:reader
 */
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "dom/dom.hpp"
#include "layout/layout_engine.hpp"

namespace chrome {

//-----------------------------------------------------------------------------
// Find-in-Page (nsFind)
//-----------------------------------------------------------------------------

struct FindOptions {
  bool caseSensitive{false};
  bool wholeWord{false};
  bool wrapAround{true};
};

struct FindMatch {
  const dom::Text* textNode{nullptr};
  const dom::Element* parentElement{nullptr};
  size_t startOffset{0};
  size_t length{0};
  std::string snippet;
  layout::Rect elementBounds{};
  bool hasBounds{false};
};

class FindInPageController {
 public:
  size_t search(const dom::Document& doc, std::string_view query,
                const FindOptions& opts = {},
                const layout::PresShell* presShell = nullptr);

  const std::vector<FindMatch>& matches() const noexcept { return mMatches; }
  const FindMatch* currentMatch() const noexcept;
  const FindMatch* nextMatch() noexcept;
  const FindMatch* prevMatch() noexcept;
  size_t currentIndex() const noexcept { return mCurrentIndex; }
  void clear() noexcept;

 private:
  void collectMatches(const dom::Node& node, std::string_view query,
                      const FindOptions& opts,
                      const layout::PresShell* presShell);

  std::vector<FindMatch> mMatches;
  size_t mCurrentIndex{0};
  FindOptions mOptions{};
};

//-----------------------------------------------------------------------------
// Firefox Reader Mode (Readability)
//-----------------------------------------------------------------------------

struct ReaderArticle {
  bool isReadable{false};
  std::string title;
  std::string byline;
  std::string siteName;
  std::string excerpt;
  std::string textContent;
  std::string cleanHtml;
  size_t wordCount{0};
  uint32_t readingTimeMinutes{1};
  double topCandidateScore{0.0};
};

class ReaderModeExtractor {
 public:
  static ReaderArticle extract(const dom::Document& doc);

  // Генерация чистой HTML-страницы about:reader с экранированным контентом.
  static std::string renderAboutReaderHtml(const ReaderArticle& article,
                                           std::string_view sourceUrl);
};

}  // namespace chrome
