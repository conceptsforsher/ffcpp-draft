/* MPL 2.0 - dom/html_parser
 *
 * Парсер HTML5 по стандарту WHATWG (перевод архитектуры parser/html/nsHtml5Tokenizer
 * и nsHtml5TreeBuilder из Gecko):
 *   - конечный автомат токенизатора (Data, TagOpen, Attributes, Comment, DOCTYPE,
 *     RawText для <style>, RcData для <title>/<textarea>, ScriptData для <script>)
 *   - декодер именованных и числовых HTML-сущностей (&#dec;, &#xhex;, &amp;, &nbsp; и др.)
 *   - построитель DOM-дерева с неявным закрытием тегов, void-элементами и
 *     восстановлением перекрещённых тегов форматирования
 *   - парсер фрагментов (innerHTML) и сериализатор HTML (outerHTML / --dump-dom)
 */
#pragma once

#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "dom/dom.hpp"

namespace dom {

struct HtmlToken {
  enum class Kind : uint8_t {
    Doctype = 0,
    StartTag,
    EndTag,
    Comment,
    Character,
    EndOfFile,
  };

  Kind kind{Kind::EndOfFile};
  std::string name;
  std::string data;
  bool selfClosing{false};
  std::vector<std::pair<std::string, std::string>> attributes;
};

// Декодирование HTML5 character references (&amp;, &lt;, &#65;, &#x1F600; и т.д.).
std::string DecodeHtmlEntities(std::string_view input, bool inAttribute = false);

// Экранирование текста и атрибутов для сериализации HTML.
std::string EscapeHtmlText(std::string_view input);
std::string EscapeHtmlAttribute(std::string_view input);

// Потоковый токенизатор HTML5.
std::vector<HtmlToken> TokenizeHtml(std::string_view html);

// Полный парсинг HTML5-документа -> dom::Document.
std::unique_ptr<Document> ParseHtmlDocument(std::string_view html,
                                            std::string_view url = "about:blank");

// Парсинг фрагмента HTML для Element::setInnerHTML.
std::vector<std::unique_ptr<Node>> ParseHtmlFragment(std::string_view html,
                                                     Document* owner);

// Сериализация поддерева DOM обратно в HTML.
std::string SerializeHtml(const Node& node, bool includeSelf = true);

}  // namespace dom
