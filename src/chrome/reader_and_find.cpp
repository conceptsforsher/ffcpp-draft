/* MPL 2.0 - chrome/reader_and_find
 *
 * Реализация FindInPageController (аналог toolkit/components/find/nsFind.cpp)
 * и ReaderModeExtractor (аналог toolkit/components/reader/Readability.js).
 */
#include "chrome/reader_and_find.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <limits>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace chrome {

namespace {

constexpr double kTopCandidateThreshold = 0.0;
constexpr size_t kReadableMinChars = 20;
constexpr size_t kReadableMinWords = 3;
constexpr size_t kWordsPerMinute = 200;

//-----------------------------------------------------------------------------
// Вспомогательные функции UTF-8 и строк
//-----------------------------------------------------------------------------

unsigned char ToLowerByte(unsigned char c) noexcept {
  if (c >= 'A' && c <= 'Z') return static_cast<unsigned char>(c + ('a' - 'A'));
  return c;
}

std::string ToLowerAscii(std::string_view s) {
  std::string out;
  out.reserve(s.size());
  for (unsigned char c : s) {
    out.push_back(static_cast<char>(ToLowerByte(c)));
  }
  return out;
}

bool IsAsciiWordChar(unsigned char c) noexcept {
  return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') ||
         (c >= 'a' && c <= 'z') || c == '_';
}

bool IsUtf8Cont(unsigned char c) noexcept {
  return (c & 0xC0u) == 0x80u;
}

size_t PrevUtf8Boundary(const std::string& s, size_t pos) noexcept {
  if (pos == 0 || pos > s.size()) return 0;
  --pos;
  while (pos > 0 && IsUtf8Cont(static_cast<unsigned char>(s[pos]))) {
    --pos;
  }
  return pos;
}

size_t NextUtf8Boundary(const std::string& s, size_t pos) noexcept {
  if (pos >= s.size()) return s.size();
  ++pos;
  while (pos < s.size() && IsUtf8Cont(static_cast<unsigned char>(s[pos]))) {
    ++pos;
  }
  return pos;
}

bool IsAsciiSpace(unsigned char c) noexcept {
  return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' ||
         c == '\v';
}

std::string TrimAscii(std::string_view s) {
  size_t start = 0;
  size_t end = s.size();
  while (start < end && IsAsciiSpace(static_cast<unsigned char>(s[start]))) {
    ++start;
  }
  while (end > start && IsAsciiSpace(static_cast<unsigned char>(s[end - 1]))) {
    --end;
  }
  return std::string(s.substr(start, end - start));
}

std::string CollapseWhitespace(std::string_view s) {
  std::string out;
  out.reserve(s.size());
  bool prevSpace = true;
  for (unsigned char c : s) {
    if (IsAsciiSpace(c)) {
      if (!prevSpace) {
        out.push_back(' ');
        prevSpace = true;
      }
    } else {
      out.push_back(static_cast<char>(c));
      prevSpace = false;
    }
  }
  if (!out.empty() && out.back() == ' ') out.pop_back();
  return out;
}

std::string EscapeHtml(std::string_view s) {
  std::string out;
  out.reserve(s.size() + 16);
  for (char c : s) {
    switch (c) {
      case '&':
        out += "&amp;";
        break;
      case '<':
        out += "&lt;";
        break;
      case '>':
        out += "&gt;";
        break;
      case '"':
        out += "&quot;";
        break;
      case '\'':
        out += "&#39;";
        break;
      default:
        out.push_back(c);
        break;
    }
  }
  return out;
}

// Разбиение идентификатора/класса на токены по разделителям и camelCase.
std::vector<std::string> SplitIdentifierTokens(std::string_view s) {
  std::vector<std::string> tokens;
  std::string cur;
  for (size_t i = 0; i < s.size(); ++i) {
    unsigned char c = static_cast<unsigned char>(s[i]);
    if (!std::isalnum(c)) {
      if (!cur.empty()) {
        tokens.push_back(std::move(cur));
        cur.clear();
      }
      continue;
    }
    if (!cur.empty() && std::isupper(c) && !std::isupper(static_cast<unsigned char>(cur.back()))) {
      tokens.push_back(std::move(cur));
      cur.clear();
    }
    cur.push_back(static_cast<char>(ToLowerByte(c)));
  }
  if (!cur.empty()) tokens.push_back(std::move(cur));
  return tokens;
}

bool HasAnyToken(const std::vector<std::string>& tokens,
                 const std::unordered_set<std::string_view>& words) {
  for (const auto& tok : tokens) {
    if (words.find(tok) != words.end()) return true;
  }
  return false;
}

bool IsSafeUrlAttribute(std::string_view raw) {
  std::string trimmed = ToLowerAscii(TrimAscii(raw));
  if (trimmed.empty()) return false;
  if (trimmed.rfind("javascript:", 0) == 0) return false;
  if (trimmed.rfind("vbscript:", 0) == 0) return false;
  if (trimmed.rfind("data:", 0) == 0) return false;
  return true;
}

//-----------------------------------------------------------------------------
// Словари стоп-слов и позитивных признаков Readability
//-----------------------------------------------------------------------------

const std::unordered_set<std::string_view>& GetStopWords() {
  static const std::unordered_set<std::string_view> kStopWords = {
      "sidebar", "banner", "ad", "ads", "advert", "advertisement", "advertising",
      "adsense", "comment", "comments", "cookie", "cookies", "popup", "modal",
      "menu", "breadcrumb", "breadcrumbs", "footer", "header", "nav",
      "navigation", "navbar", "share", "sharing", "social", "promo", "sponsor",
      "sponsored", "newsletter", "overlay", "widget", "related", "recommend",
      "recommended", "pagination", "pager", "toolbar", "masthead", "subscribe",
      "login", "signup", "disclaimer", "hidden", "skip",
  };
  return kStopWords;
}

const std::unordered_set<std::string_view>& GetPositiveWords() {
  static const std::unordered_set<std::string_view> kPositiveWords = {
      "article", "content", "main", "post", "entry", "story", "blog",
      "text", "body", "readability", "readable",
  };
  return kPositiveWords;
}

bool HasStopOrPositive(const dom::Element& el, bool& hasStop, bool& hasPos) {
  hasStop = false;
  hasPos = false;
  auto check = [&](std::string_view raw) {
    if (raw.empty()) return;
    auto tokens = SplitIdentifierTokens(raw);
    if (HasAnyToken(tokens, GetStopWords())) hasStop = true;
    if (HasAnyToken(tokens, GetPositiveWords())) hasPos = true;
  };
  check(el.id());
  check(el.className());
  return hasStop || hasPos;
}

bool IsAlwaysNonContentTag(std::string_view tagLower) {
  return tagLower == "script" || tagLower == "style" || tagLower == "noscript" ||
         tagLower == "template" || tagLower == "nav" || tagLower == "footer" ||
         tagLower == "aside" || tagLower == "header" || tagLower == "form" ||
         tagLower == "svg" || tagLower == "iframe" || tagLower == "object" ||
         tagLower == "embed" || tagLower == "canvas" || tagLower == "audio" ||
         tagLower == "video";
}

//-----------------------------------------------------------------------------
// Извлечение текста, подсчёт знаков/запятых/link density
//-----------------------------------------------------------------------------

void CollectRawText(const dom::Node& node, std::string& out) {
  if (node.nodeType() == dom::NodeType::Text) {
    const auto& txt = static_cast<const dom::Text&>(node).data();
    out += txt;
    return;
  }
  if (node.nodeType() == dom::NodeType::Element) {
    const auto& el = static_cast<const dom::Element&>(node);
    std::string tag = ToLowerAscii(el.localName());
    if (tag == "script" || tag == "style" || tag == "noscript" ||
        tag == "template" || tag == "svg") {
      return;
    }
    bool stop = false;
    bool pos = false;
    HasStopOrPositive(el, stop, pos);
    if (stop && !pos && !IsAlwaysNonContentTag(tag)) {
      return;
    }
  }
  for (const auto& child : node.childNodes()) {
    if (child) CollectRawText(*child, out);
  }
}

struct LinkStats {
  size_t totalChars{0};
  size_t linkChars{0};
};

void MeasureLinkDensityRec(const dom::Node& node, bool insideLink,
                           LinkStats& stats) {
  if (node.nodeType() == dom::NodeType::Text) {
    const std::string& d = static_cast<const dom::Text&>(node).data();
    size_t nonWs = 0;
    for (unsigned char c : d) {
      if (!IsAsciiSpace(c)) ++nonWs;
    }
    stats.totalChars += nonWs;
    if (insideLink) stats.linkChars += nonWs;
    return;
  }
  if (node.nodeType() == dom::NodeType::Element) {
    const auto& el = static_cast<const dom::Element&>(node);
    std::string tag = ToLowerAscii(el.localName());
    if (tag == "script" || tag == "style" || tag == "noscript" ||
        tag == "template" || tag == "svg") {
      return;
    }
    if (tag == "a") insideLink = true;
  }
  for (const auto& ch : node.childNodes()) {
    if (ch) MeasureLinkDensityRec(*ch, insideLink, stats);
  }
}

double ComputeLinkDensity(const dom::Element& el) {
  LinkStats stats;
  MeasureLinkDensityRec(el, false, stats);
  if (stats.totalChars == 0) return 0.0;
  double density = static_cast<double>(stats.linkChars) /
                   static_cast<double>(stats.totalChars);
  return std::clamp(density, 0.0, 1.0);
}

size_t CountAsciiCommas(std::string_view s) noexcept {
  size_t count = 0;
  for (char c : s) {
    if (c == ',' || c == ';') ++count;
  }
  return count;
}

size_t CountNonWhitespaceChars(std::string_view s) noexcept {
  size_t count = 0;
  for (unsigned char c : s) {
    if (!IsAsciiSpace(c)) ++count;
  }
  return count;
}

//-----------------------------------------------------------------------------
// Санитизация и сериализация cleanHtml
//-----------------------------------------------------------------------------

bool IsAllowedCleanTag(std::string_view tagLower) {
  return tagLower == "h1" || tagLower == "h2" || tagLower == "h3" ||
         tagLower == "h4" || tagLower == "h5" || tagLower == "h6" ||
         tagLower == "p" || tagLower == "ul" || tagLower == "ol" ||
         tagLower == "li" || tagLower == "blockquote" || tagLower == "pre" ||
         tagLower == "code" || tagLower == "em" || tagLower == "strong" ||
         tagLower == "a" || tagLower == "img" || tagLower == "br" ||
         tagLower == "hr" || tagLower == "figure" || tagLower == "figcaption";
}

void SerializeCleanNode(const dom::Node& node, std::string& htmlOut,
                        std::string& textOut, bool inPre) {
  if (node.nodeType() == dom::NodeType::Text) {
    const std::string& data = static_cast<const dom::Text&>(node).data();
    if (data.empty()) return;
    htmlOut += EscapeHtml(data);
    textOut += data;
    return;
  }
  if (node.nodeType() != dom::NodeType::Element) return;

  const auto& el = static_cast<const dom::Element&>(node);
  std::string tag = ToLowerAscii(el.localName());

  // Полностью удаляем опасные и неконтентные поддеревья.
  if (IsAlwaysNonContentTag(tag)) return;
  bool stop = false;
  bool pos = false;
  HasStopOrPositive(el, stop, pos);
  if (stop && !pos) return;

  if (tag == "img") {
    std::string src = TrimAscii(el.getAttribute("src"));
    std::string alt = TrimAscii(el.getAttribute("alt"));
    if (src.empty() || !IsSafeUrlAttribute(src)) return;
    htmlOut += "<img src=\"";
    htmlOut += EscapeHtml(src);
    htmlOut += "\"";
    if (!alt.empty()) {
      htmlOut += " alt=\"";
      htmlOut += EscapeHtml(alt);
      htmlOut += "\"";
    }
    htmlOut += ">";
    return;
  }

  if (!IsAllowedCleanTag(tag)) {
    // Неразрешённый контейнер (div/section/span/article и т.п.) разворачиваем,
    // сохраняя при этом санитизированное потомство.
    for (const auto& ch : el.childNodes()) {
      if (ch) SerializeCleanNode(*ch, htmlOut, textOut, inPre);
    }
    return;
  }

  bool nextInPre = inPre || tag == "pre";

  if (tag == "br" || tag == "hr") {
    htmlOut += "<" + tag + ">";
    if (!textOut.empty() && textOut.back() != ' ' && textOut.back() != '\n') {
      textOut.push_back(' ');
    }
    return;
  }

  htmlOut += "<" + tag;
  if (tag == "a") {
    std::string href = TrimAscii(el.getAttribute("href"));
    if (!href.empty() && IsSafeUrlAttribute(href)) {
      htmlOut += " href=\"";
      htmlOut += EscapeHtml(href);
      htmlOut += "\"";
    }
  }
  htmlOut += ">";

  bool isBlock = (tag == "p" || tag == "h1" || tag == "h2" || tag == "h3" ||
                  tag == "h4" || tag == "h5" || tag == "h6" ||
                  tag == "li" || tag == "blockquote" || tag == "pre" ||
                  tag == "figure" || tag == "figcaption");
  if (isBlock && !textOut.empty() && textOut.back() != '\n') {
    textOut.push_back('\n');
  }

  for (const auto& ch : el.childNodes()) {
    if (ch) SerializeCleanNode(*ch, htmlOut, textOut, nextInPre);
  }

  htmlOut += "</" + tag + ">";

  if (isBlock && !textOut.empty() && textOut.back() != '\n') {
    textOut.push_back('\n');
  }
}

size_t CountWords(std::string_view text) noexcept {
  size_t words = 0;
  bool inWord = false;
  for (unsigned char c : text) {
    if (IsAsciiSpace(c)) {
      inWord = false;
    } else if (!inWord) {
      inWord = true;
      ++words;
    }
  }
  return words;
}

}  // namespace

//-----------------------------------------------------------------------------
// FindInPageController
//-----------------------------------------------------------------------------

void FindInPageController::collectMatches(const dom::Node& node,
                                          std::string_view query,
                                          const FindOptions& opts,
                                          const layout::PresShell* presShell) {
  if (node.nodeType() == dom::NodeType::Element) {
    const auto& el = static_cast<const dom::Element&>(node);
    std::string tag = ToLowerAscii(el.localName());
    if (tag == "head" || tag == "script" || tag == "style" ||
        tag == "noscript" || tag == "template" || tag == "title" ||
        tag == "meta" || tag == "link") {
      return;
    }
    if (el.hasAttribute("hidden") ||
        el.computedStyle.display == style::values::specified::Display::None ||
        el.computedStyle.visibility !=
            style::values::specified::Visibility::Visible) {
      return;
    }
    std::string ariaHidden = ToLowerAscii(el.getAttribute("aria-hidden"));
    if (ariaHidden == "true") return;
  }

  if (node.nodeType() == dom::NodeType::Text) {
    const auto& textNode = static_cast<const dom::Text&>(node);
    const std::string& text = textNode.data();
    if (text.empty()) return;

    std::string foldedText =
        opts.caseSensitive ? text : ToLowerAscii(text);
    std::string foldedQuery =
        opts.caseSensitive ? std::string(query) : ToLowerAscii(query);
    const size_t qLen = foldedQuery.size();
    if (qLen == 0 || qLen > foldedText.size()) return;

    size_t searchPos = 0;
    while (searchPos + qLen <= foldedText.size()) {
      size_t found = foldedText.find(foldedQuery, searchPos);
      if (found == std::string::npos) break;

      bool valid = true;
      if (opts.wholeWord) {
        if (found > 0) {
          unsigned char prev = static_cast<unsigned char>(text[found - 1]);
          if (IsAsciiWordChar(prev) || IsUtf8Cont(prev)) valid = false;
        }
        size_t endPos = found + qLen;
        if (valid && endPos < text.size()) {
          unsigned char next = static_cast<unsigned char>(text[endPos]);
          if (IsAsciiWordChar(next) || IsUtf8Cont(next)) valid = false;
        }
      }

      if (valid) {
        // Контекст сниппета ±24 символа (с сохранением границ UTF-8).
        size_t ctxStart = found;
        for (int i = 0; i < 24 && ctxStart > 0; ++i) {
          ctxStart = PrevUtf8Boundary(text, ctxStart);
        }
        size_t ctxEnd = found + qLen;
        for (int i = 0; i < 24 && ctxEnd < text.size(); ++i) {
          ctxEnd = NextUtf8Boundary(text, ctxEnd);
        }

        FindMatch m;
        m.textNode = &textNode;
        m.parentElement = textNode.parentElement();
        m.startOffset = found;
        m.length = qLen;
        m.snippet = text.substr(ctxStart, ctxEnd - ctxStart);
        if (presShell && m.parentElement) {
          if (const layout::LayoutBox* box =
                  presShell->findBoxForElement(m.parentElement)) {
            m.elementBounds = box->borderBox();
            m.hasBounds = true;
          }
        }
        mMatches.push_back(std::move(m));
      }

      searchPos = found + std::max<size_t>(1, qLen);
    }
    return;
  }

  for (const auto& child : node.childNodes()) {
    if (child) collectMatches(*child, query, opts, presShell);
  }
}

size_t FindInPageController::search(const dom::Document& doc,
                                    std::string_view query,
                                    const FindOptions& opts,
                                    const layout::PresShell* presShell) {
  mOptions = opts;
  mCurrentIndex = 0;
  mMatches.clear();
  if (query.empty()) return 0;
  collectMatches(doc, query, opts, presShell);
  return mMatches.size();
}

const FindMatch* FindInPageController::currentMatch() const noexcept {
  if (mMatches.empty() || mCurrentIndex >= mMatches.size()) return nullptr;
  return &mMatches[mCurrentIndex];
}

const FindMatch* FindInPageController::nextMatch() noexcept {
  if (mMatches.empty()) return nullptr;
  if (mCurrentIndex + 1 < mMatches.size()) {
    ++mCurrentIndex;
  } else if (mOptions.wrapAround) {
    mCurrentIndex = 0;
  }
  return &mMatches[mCurrentIndex];
}

const FindMatch* FindInPageController::prevMatch() noexcept {
  if (mMatches.empty()) return nullptr;
  if (mCurrentIndex > 0) {
    --mCurrentIndex;
  } else if (mOptions.wrapAround) {
    mCurrentIndex = mMatches.size() - 1;
  }
  return &mMatches[mCurrentIndex];
}

void FindInPageController::clear() noexcept {
  mMatches.clear();
  mCurrentIndex = 0;
}

//-----------------------------------------------------------------------------
// ReaderModeExtractor
//-----------------------------------------------------------------------------

ReaderArticle ReaderModeExtractor::extract(const dom::Document& doc) {
  ReaderArticle article;

  // 1. Извлечение метаданных из <meta>, <title>, <h1> и элементов author/byline.
  std::string ogTitle;
  std::string ogSiteName;
  std::string metaDescription;
  std::string metaAuthor;
  std::string firstH1;
  std::string authorElementText;
  std::string firstParagraphText;

  auto walkMeta = [&](auto&& self, const dom::Node& node) -> void {
    if (node.nodeType() == dom::NodeType::Element) {
      const auto& el = static_cast<const dom::Element&>(node);
      std::string tag = ToLowerAscii(el.localName());
      if (tag == "meta") {
        std::string key = ToLowerAscii(el.getAttribute("property"));
        if (key.empty()) key = ToLowerAscii(el.getAttribute("name"));
        std::string content = TrimAscii(el.getAttribute("content"));
        if (!content.empty()) {
          if (key == "og:title" && ogTitle.empty()) {
            ogTitle = CollapseWhitespace(content);
          } else if (key == "og:site_name" && ogSiteName.empty()) {
            ogSiteName = CollapseWhitespace(content);
          } else if ((key == "description" || key == "og:description") &&
                     metaDescription.empty()) {
            metaDescription = CollapseWhitespace(content);
          } else if (key == "author" && metaAuthor.empty()) {
            metaAuthor = CollapseWhitespace(content);
          }
        }
        return;
      }
      if (tag == "script" || tag == "style" || tag == "noscript" ||
          tag == "svg") {
        return;
      }
      if (tag == "h1" && firstH1.empty()) {
        std::string raw;
        CollectRawText(el, raw);
        std::string clean = CollapseWhitespace(raw);
        if (!clean.empty()) firstH1 = std::move(clean);
      }
      if (tag == "p" && firstParagraphText.empty()) {
        std::string raw;
        CollectRawText(el, raw);
        std::string clean = CollapseWhitespace(raw);
        if (!clean.empty()) firstParagraphText = std::move(clean);
      }
      if (authorElementText.empty()) {
        bool stop = false;
        bool pos = false;
        HasStopOrPositive(el, stop, pos);
        auto idTokens = SplitIdentifierTokens(el.id());
        auto clsTokens = SplitIdentifierTokens(el.className());
        static const std::unordered_set<std::string_view> kAuthorWords = {
            "author", "byline"};
        if (!stop &&
            (HasAnyToken(idTokens, kAuthorWords) ||
             HasAnyToken(clsTokens, kAuthorWords))) {
          std::string raw;
          CollectRawText(el, raw);
          std::string clean = CollapseWhitespace(raw);
          if (!clean.empty() && clean.size() <= 120) {
            authorElementText = std::move(clean);
          }
        }
      }
    }
    for (const auto& ch : node.childNodes()) {
      if (ch) self(self, *ch);
    }
  };
  walkMeta(walkMeta, doc);

  article.title = !ogTitle.empty() ? ogTitle
                  : !firstH1.empty() ? firstH1
                  : CollapseWhitespace(doc.title());
  article.byline =
      !metaAuthor.empty() ? metaAuthor : authorElementText;
  article.siteName = ogSiteName;
  article.excerpt = !metaDescription.empty() ? metaDescription : firstParagraphText;
  if (article.excerpt.size() > 260) {
    size_t cut = 260;
    while (cut > 0 && IsUtf8Cont(static_cast<unsigned char>(article.excerpt[cut]))) {
      --cut;
    }
    article.excerpt = article.excerpt.substr(0, cut) + "...";
  }

  // 2. Скоринг кандидатов алгоритмом Mozilla Readability.
  struct Candidate {
    const dom::Element* el{nullptr};
    double score{0.0};
  };
  std::vector<Candidate> candidates;
  std::unordered_map<const dom::Element*, size_t> candIndex;

  auto getOrAddCandidate = [&](const dom::Element* el) -> size_t {
    auto it = candIndex.find(el);
    if (it != candIndex.end()) return it->second;
    size_t idx = candidates.size();
    candidates.push_back({el, 0.0});
    candIndex[el] = idx;
    return idx;
  };

  std::unordered_set<const dom::Element*> visited;
  auto scoreTree = [&](auto&& self, const dom::Element& el) -> void {
    visited.insert(&el);
    std::string tag = ToLowerAscii(el.localName());
    if (IsAlwaysNonContentTag(tag)) return;

    bool hasStop = false;
    bool hasPos = false;
    HasStopOrPositive(el, hasStop, hasPos);
    if (hasStop && !hasPos) return;

    // Если элемент сам является кандидатом по тегу/классу, гарантируем его в списке.
    if (tag == "article" || tag == "main" || hasPos) {
      getOrAddCandidate(&el);
    }

    if (tag == "p" || tag == "pre" || tag == "blockquote") {
      std::string raw;
      CollectRawText(el, raw);
      std::string text = CollapseWhitespace(raw);
      size_t len = CountNonWhitespaceChars(text);
      if (len > 0) {
        size_t commas = CountAsciiCommas(text);
        double paraScore = 1.0 + static_cast<double>(commas);
        paraScore += std::min(static_cast<double>(len) / 100.0, 3.0);

        const dom::Element* parent = el.parentElement();
        if (parent) {
          size_t pIdx = getOrAddCandidate(parent);
          candidates[pIdx].score += paraScore;  // 100% родителю
          const dom::Element* grand = parent->parentElement();
          if (grand) {
            size_t gIdx = getOrAddCandidate(grand);
            candidates[gIdx].score += paraScore * 0.5;  // 50% прародителю
          }
        } else {
          size_t selfIdx = getOrAddCandidate(&el);
          candidates[selfIdx].score += paraScore;
        }
      }
    }

    for (const auto& ch : el.childNodes()) {
      if (ch && ch->nodeType() == dom::NodeType::Element) {
        self(self, static_cast<const dom::Element&>(*ch));
      }
    }
  };

  const dom::Element* rootEl = doc.body();
  if (!rootEl) rootEl = doc.documentElement();
  if (rootEl) {
    scoreTree(scoreTree, *rootEl);
  } else {
    // Документ может содержать элементы напрямую в корне (без html/body).
    for (const auto& ch : doc.childNodes()) {
      if (ch && ch->nodeType() == dom::NodeType::Element) {
        scoreTree(scoreTree, static_cast<const dom::Element&>(*ch));
      }
    }
  }

  // Дополнительные бонусы/штрафы по Mozilla Readability.
  const dom::Element* bestEl = nullptr;
  double bestScore = 0.0;

  for (auto& cand : candidates) {
    const dom::Element* el = cand.el;
    if (!el) continue;
    std::string tag = ToLowerAscii(el->localName());
    bool hasStop = false;
    bool hasPos = false;
    HasStopOrPositive(*el, hasStop, hasPos);

    if (tag == "article") {
      cand.score += 25.0;
    } else if (tag == "main") {
      cand.score += 20.0;
    }
    if (hasPos) {
      cand.score += 25.0;
    }
    double linkDensity = ComputeLinkDensity(*el);
    cand.score *= (1.0 - linkDensity);

    if (cand.score > bestScore) {
      bestScore = cand.score;
      bestEl = el;
    }
  }

  // Резервный выбор, если параграфов нет, но внутри есть читаемый текст.
  if (!bestEl && rootEl) {
    std::string bodyText;
    CollectRawText(*rootEl, bodyText);
    std::string collapsed = CollapseWhitespace(bodyText);
    if (CountNonWhitespaceChars(collapsed) >= kReadableMinChars) {
      bestEl = rootEl;
      bestScore = 1.0;
    }
  }

  if (bestEl && bestScore > kTopCandidateThreshold) {
    article.topCandidateScore = bestScore;
    SerializeCleanNode(*bestEl, article.cleanHtml, article.textContent, false);
    // Нормализуем переводы строк в textContent.
    std::string normText;
    normText.reserve(article.textContent.size());
    bool prevNewline = false;
    bool prevSpace = false;
    for (unsigned char c : article.textContent) {
      if (c == '\n' || c == '\r') {
        if (!prevNewline && !normText.empty()) {
          normText.push_back('\n');
          prevNewline = true;
        }
        prevSpace = false;
      } else if (IsAsciiSpace(c)) {
        if (!prevSpace && !prevNewline) {
          normText.push_back(' ');
          prevSpace = true;
        }
      } else {
        normText.push_back(static_cast<char>(c));
        prevNewline = false;
        prevSpace = false;
      }
    }
    article.textContent = TrimAscii(normText);

    article.wordCount = CountWords(article.textContent);
    size_t totalNonWs = CountNonWhitespaceChars(article.textContent);
    article.isReadable =
        article.wordCount >= kReadableMinWords &&
        totalNonWs >= kReadableMinChars;
    size_t mins =
        (article.wordCount + kWordsPerMinute - 1) / kWordsPerMinute;
    if (mins < 1) mins = 1;
    if (mins > std::numeric_limits<uint32_t>::max()) {
      mins = std::numeric_limits<uint32_t>::max();
    }
    article.readingTimeMinutes = static_cast<uint32_t>(mins);
  } else {
    article.wordCount = 0;
    article.readingTimeMinutes = 1;
    article.isReadable = false;
  }

  return article;
}

std::string ReaderModeExtractor::renderAboutReaderHtml(
    const ReaderArticle& article, std::string_view sourceUrl) {
  std::string html;
  html.reserve(article.cleanHtml.size() + 2048);

  std::string safeTitle =
      article.title.empty() ? "Reader View" : EscapeHtml(article.title);
  std::string safeSite =
      article.siteName.empty() ? "about:reader" : EscapeHtml(article.siteName);
  std::string safeUrl = EscapeHtml(sourceUrl);

  html += "<!DOCTYPE html>\n<html lang=\"en\">\n<head>\n";
  html += "<meta charset=\"utf-8\">\n";
  html +=
      "<meta name=\"viewport\" content=\"width=device-width, "
      "initial-scale=1\">\n";
  html += "<title>" + safeTitle + " - Firefox Reader View</title>\n";
  html += "<style>\n"
          ":root { color-scheme: light dark; }\n"
          "body { margin: 0; background: #fbfbfe; color: #15141a; "
          "font-family: -apple-system, BlinkMacSystemFont, 'Segoe UI', "
          "Roboto, sans-serif; line-height: 1.75; }\n"
          ".reader-container { max-width: 42rem; margin: 0 auto; "
          "padding: 2rem 1.25rem 4rem; }\n"
          ".reader-toolbar { display: flex; justify-content: space-between; "
          "align-items: center; font-size: 0.85rem; color: #5b5b66; "
          "border-bottom: 1px solid #e0e0e6; padding-bottom: 0.75rem; "
          "margin-bottom: 1.75rem; }\n"
          ".reader-badge { background: #0060df; color: #fff; "
          "padding: 0.15rem 0.6rem; border-radius: 999px; font-weight: 600; }\n"
          "h1.reader-title { font-size: 2rem; line-height: 1.25; "
          "margin: 0 0 0.5rem; }\n"
          ".reader-byline { color: #5b5b66; font-size: 0.95rem; "
          "margin-bottom: 1rem; }\n"
          ".reader-excerpt { font-size: 1.1rem; color: #3e3e47; "
          "border-left: 3px solid #0060df; padding-left: 1rem; "
          "margin: 0 0 1.75rem; }\n"
          ".reader-content img { max-width: 100%; height: auto; "
          "border-radius: 6px; }\n"
          ".reader-content pre { background: #eeeef4; padding: 1rem; "
          "overflow-x: auto; border-radius: 6px; }\n"
          ".reader-content code { font-family: monospace; }\n"
          ".reader-content a { color: #0060df; }\n"
          ".reader-content blockquote { border-left: 3px solid #8f8f9d; "
          "margin-left: 0; padding-left: 1rem; color: #52525e; }\n"
          ".reader-footer { margin-top: 3rem; padding-top: 1rem; "
          "border-top: 1px solid #e0e0e6; font-size: 0.85rem; "
          "color: #5b5b66; }\n"
          "@media (prefers-color-scheme: dark) {\n"
          "  body { background: #1c1b22; color: #fbfbfe; }\n"
          "  .reader-excerpt, .reader-content blockquote { color: #cfcfd8; }\n"
          "  .reader-content pre { background: #2b2a33; }\n"
          "  .reader-toolbar, .reader-byline, .reader-footer { "
          "color: #a8a8b8; border-color: #3a3944; }\n"
          "}\n"
          "</style>\n</head>\n<body>\n";
  html += "<main class=\"reader-container\">\n";
  html += "<header class=\"reader-toolbar\">\n";
  html += "  <span class=\"reader-site\">" + safeSite + "</span>\n";
  html += "  <span class=\"reader-badge\">" +
          std::to_string(article.readingTimeMinutes) + " min read &middot; " +
          std::to_string(article.wordCount) + " words</span>\n";
  html += "</header>\n";
  html += "<h1 class=\"reader-title\">" + safeTitle + "</h1>\n";
  if (!article.byline.empty()) {
    html += "<div class=\"reader-byline\">" + EscapeHtml(article.byline) +
            "</div>\n";
  }
  if (!article.excerpt.empty()) {
    html += "<p class=\"reader-excerpt\">" + EscapeHtml(article.excerpt) +
            "</p>\n";
  }
  html += "<article class=\"reader-content\">\n";
  html += article.cleanHtml;
  html += "\n</article>\n";
  if (!sourceUrl.empty()) {
    html += "<footer class=\"reader-footer\">Source: " + safeUrl +
            "</footer>\n";
  }
  html += "</main>\n</body>\n</html>\n";
  return html;
}

}  // namespace chrome
