/* MPL 2.0 - dom/html_parser
 *
 * Реализация WHATWG HTML5 токенизатора, декодера сущностей, TreeBuilder
 * и HTML-сериализатора (перевод архитектуры parser/html/nsHtml5Tokenizer +
 * nsHtml5TreeBuilder из Gecko).
 */
#include "dom/html_parser.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <unordered_map>
#include <unordered_set>

namespace dom {

namespace {

std::string ToLowerAscii(std::string_view s) {
  std::string out;
  out.reserve(s.size());
  for (unsigned char c : s) out.push_back(static_cast<char>(std::tolower(c)));
  return out;
}

void AppendUtf8(uint32_t cp, std::string& out) {
  // WHATWG §13.2.5.73: переназначение C1 (0x80..0x9F) по таблице Windows-1252.
  static constexpr uint16_t kWin1252C1[32] = {
      0x20AC, 0x0081, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021,
      0x02C6, 0x2030, 0x0160, 0x2039, 0x0152, 0x008D, 0x017D, 0x008F,
      0x0090, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014,
      0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0x009D, 0x017E, 0x0178};
  if (cp >= 0x80U && cp <= 0x9FU) {
    cp = kWin1252C1[cp - 0x80U];
  }
  if (cp == 0 || cp > 0x10FFFFU || (cp >= 0xD800U && cp <= 0xDFFFU)) {
    cp = 0xFFFDU;
  }
  if (cp < 0x80U) {
    out.push_back(static_cast<char>(cp));
  } else if (cp < 0x800U) {
    out.push_back(static_cast<char>(0xC0U | (cp >> 6)));
    out.push_back(static_cast<char>(0x80U | (cp & 0x3FU)));
  } else if (cp < 0x10000U) {
    out.push_back(static_cast<char>(0xE0U | (cp >> 12)));
    out.push_back(static_cast<char>(0x80U | ((cp >> 6) & 0x3FU)));
    out.push_back(static_cast<char>(0x80U | (cp & 0x3FU)));
  } else {
    out.push_back(static_cast<char>(0xF0U | (cp >> 18)));
    out.push_back(static_cast<char>(0x80U | ((cp >> 12) & 0x3FU)));
    out.push_back(static_cast<char>(0x80U | ((cp >> 6) & 0x3FU)));
    out.push_back(static_cast<char>(0x80U | (cp & 0x3FU)));
  }
}

bool IsVoidTag(std::string_view tag) {
  static const std::unordered_set<std::string_view> kVoid = {
      "area", "base", "br", "col", "embed", "hr", "img",
      "input", "link", "meta", "param", "source", "track", "wbr"};
  return kVoid.count(tag) > 0;
}

bool IsRawTextTag(std::string_view tag) {
  return tag == "style" || tag == "xmp" || tag == "iframe" ||
         tag == "noembed" || tag == "noframes";
}

bool IsRcDataTag(std::string_view tag) {
  return tag == "title" || tag == "textarea";
}

bool ClosesParagraph(std::string_view tag) {
  static const std::unordered_set<std::string_view> kCloseP = {
      "address", "article", "aside", "blockquote", "details", "div", "dl",
      "fieldset", "figcaption", "figure", "footer", "form", "h1", "h2", "h3",
      "h4", "h5", "h6", "header", "hgroup", "hr", "main", "menu", "nav", "ol",
      "p", "pre", "section", "table", "ul"};
  return kCloseP.count(tag) > 0;
}

bool IsHeadOnlyTag(std::string_view tag) {
  return tag == "base" || tag == "link" || tag == "meta" || tag == "title" ||
         tag == "style" || tag == "noscript";
}

bool IsFormattingTag(std::string_view tag) {
  return tag == "b" || tag == "strong" || tag == "i" || tag == "em" ||
         tag == "u" || tag == "s" || tag == "small" || tag == "code" ||
         tag == "a";
}

}  // namespace

std::string DecodeHtmlEntities(std::string_view input, bool inAttribute) {
  static const std::unordered_map<std::string_view, const char*> kEntities = {
      {"amp", "&"}, {"AMP", "&"}, {"lt", "<"}, {"LT", "<"}, {"gt", ">"},
      {"GT", ">"}, {"quot", "\""}, {"QUOT", "\""}, {"apos", "'"},
      {"nbsp", "\xC2\xA0"}, {"copy", "\xC2\xA9"}, {"COPY", "\xC2\xA9"},
      {"reg", "\xC2\xAE"}, {"REG", "\xC2\xAE"}, {"trade", "\xE2\x84\xA2"},
      {"mdash", "\xE2\x80\x94"}, {"ndash", "\xE2\x80\x93"},
      {"hellip", "\xE2\x80\xA6"}, {"laquo", "\xC2\xAB"}, {"raquo", "\xC2\xBB"},
      {"lsquo", "\xE2\x80\x98"}, {"rsquo", "\xE2\x80\x99"},
      {"ldquo", "\xE2\x80\x9C"}, {"rdquo", "\xE2\x80\x9D"},
      {"bull", "\xE2\x80\xA2"}, {"middot", "\xC2\xB7"},
      {"euro", "\xE2\x82\xAC"}, {"pound", "\xC2\xA3"}, {"yen", "\xC2\xA5"},
      {"cent", "\xC2\xA2"}, {"times", "\xC3\x97"}, {"divide", "\xC3\xB7"},
      {"plusmn", "\xC2\xB1"}, {"deg", "\xC2\xB0"}, {"sect", "\xC2\xA7"},
      {"para", "\xC2\xB6"}, {"larr", "\xE2\x86\x90"}, {"uarr", "\xE2\x86\x91"},
      {"rarr", "\xE2\x86\x92"}, {"darr", "\xE2\x86\x93"},
      {"harr", "\xE2\x86\x94"}, {"check", "\xE2\x9C\x93"},
      {"cross", "\xE2\x9C\x97"}, {"hearts", "\xE2\x99\xA5"},
      {"spades", "\xE2\x99\xA0"}, {"clubs", "\xE2\x99\xA3"},
      {"diams", "\xE2\x99\xA6"}, {"minus", "\xE2\x88\x92"},
      {"infin", "\xE2\x88\x9E"}, {"ne", "\xE2\x89\xA0"},
      {"le", "\xE2\x89\xA4"}, {"ge", "\xE2\x89\xA5"},
  };

  std::string out;
  out.reserve(input.size());
  size_t i = 0;
  const size_t n = input.size();
  while (i < n) {
    if (input[i] != '&') {
      out.push_back(input[i++]);
      continue;
    }
    size_t start = i + 1;
    if (start >= n) {
      out.push_back('&');
      break;
    }
    if (input[start] == '#') {
      size_t p = start + 1;
      bool hex = false;
      if (p < n && (input[p] == 'x' || input[p] == 'X')) {
        hex = true;
        ++p;
      }
      size_t digitStart = p;
      uint32_t cp = 0;
      while (p < n) {
        char c = input[p];
        uint32_t d = 0;
        if (c >= '0' && c <= '9') d = static_cast<uint32_t>(c - '0');
        else if (hex && c >= 'a' && c <= 'f') d = static_cast<uint32_t>(c - 'a' + 10);
        else if (hex && c >= 'A' && c <= 'F') d = static_cast<uint32_t>(c - 'A' + 10);
        else break;
        if (cp <= 0x10FFFFU) cp = cp * (hex ? 16U : 10U) + d;
        ++p;
      }
      if (p > digitStart) {
        if (p < n && input[p] == ';') ++p;
        AppendUtf8(cp, out);
        i = p;
        continue;
      }
    } else if (std::isalpha(static_cast<unsigned char>(input[start]))) {
      size_t p = start;
      while (p < n && std::isalnum(static_cast<unsigned char>(input[p])) &&
             p - start < 32) {
        ++p;
      }
      bool hasSemi = (p < n && input[p] == ';');
      std::string_view name = input.substr(start, p - start);
      auto it = kEntities.find(name);
      // В атрибуте без ';' не декодируем, если следом '=' или буква/цифра (WHATWG §13.2.5.73).
      bool blockedInAttr =
          inAttribute && !hasSemi && p < n &&
          (input[p] == '=' || std::isalnum(static_cast<unsigned char>(input[p])));
      if (it != kEntities.end() && !blockedInAttr && (hasSemi || name == "amp" ||
          name == "lt" || name == "gt" || name == "quot" || name == "nbsp" ||
          name == "copy" || name == "reg")) {
        out.append(it->second);
        i = hasSemi ? (p + 1) : p;
        continue;
      }
    }
    out.push_back('&');
    ++i;
  }
  return out;
}

std::string EscapeHtmlText(std::string_view input) {
  std::string out;
  out.reserve(input.size());
  for (char c : input) {
    if (c == '&') out.append("&amp;");
    else if (c == '<') out.append("&lt;");
    else if (c == '>') out.append("&gt;");
    else out.push_back(c);
  }
  return out;
}

std::string EscapeHtmlAttribute(std::string_view input) {
  std::string out;
  out.reserve(input.size());
  for (char c : input) {
    if (c == '&') out.append("&amp;");
    else if (c == '"') out.append("&quot;");
    else if (c == '<') out.append("&lt;");
    else if (c == '>') out.append("&gt;");
    else out.push_back(c);
  }
  return out;
}

//-----------------------------------------------------------------------------
// Конечный автомат токенизатора HTML5 (WHATWG §13.2.5)
//-----------------------------------------------------------------------------

std::vector<HtmlToken> TokenizeHtml(std::string_view html) {
  std::vector<HtmlToken> tokens;
  size_t pos = 0;
  const size_t n = html.size();

  auto emitText = [&](std::string text) {
    if (text.empty()) return;
    if (!tokens.empty() && tokens.back().kind == HtmlToken::Kind::Character) {
      tokens.back().data.append(text);
    } else {
      HtmlToken t;
      t.kind = HtmlToken::Kind::Character;
      t.data = std::move(text);
      tokens.push_back(std::move(t));
    }
  };

  while (pos < n) {
    size_t lt = html.find('<', pos);
    if (lt == std::string_view::npos) {
      emitText(DecodeHtmlEntities(html.substr(pos), false));
      break;
    }
    if (lt > pos) {
      emitText(DecodeHtmlEntities(html.substr(pos, lt - pos), false));
    }
    pos = lt;

    if (pos + 1 >= n) {
      emitText("<");
      break;
    }

    // Комментарий <!-- ... -->
    if (pos + 4 <= n && html.compare(pos, 4, "<!--") == 0) {
      size_t end = html.find("-->", pos + 4);
      HtmlToken t;
      t.kind = HtmlToken::Kind::Comment;
      if (end == std::string_view::npos) {
        t.data.assign(html.substr(pos + 4));
        pos = n;
      } else {
        t.data.assign(html.substr(pos + 4, end - (pos + 4)));
        pos = end + 3;
      }
      tokens.push_back(std::move(t));
      continue;
    }

    // <!DOCTYPE ...>
    if (pos + 9 <= n &&
        ToLowerAscii(html.substr(pos, 9)) == "<!doctype") {
      size_t gt = html.find('>', pos + 9);
      HtmlToken t;
      t.kind = HtmlToken::Kind::Doctype;
      std::string_view inner =
          (gt == std::string_view::npos)
              ? html.substr(pos + 9)
              : html.substr(pos + 9, gt - (pos + 9));
      size_t s = 0;
      while (s < inner.size() && std::isspace(static_cast<unsigned char>(inner[s]))) ++s;
      size_t e = s;
      while (e < inner.size() && !std::isspace(static_cast<unsigned char>(inner[e]))) ++e;
      t.name = ToLowerAscii(inner.substr(s, e - s));
      if (t.name.empty()) t.name = "html";
      tokens.push_back(std::move(t));
      pos = (gt == std::string_view::npos) ? n : gt + 1;
      continue;
    }

    // Прочие декларации (например <![CDATA[...]]>) -> как комментарий/текст.
    if (html[pos + 1] == '!') {
      size_t gt = html.find('>', pos + 2);
      pos = (gt == std::string_view::npos) ? n : gt + 1;
      continue;
    }

    // Закрывающий тег </tag>
    if (html[pos + 1] == '/') {
      size_t p = pos + 2;
      if (p < n && std::isalpha(static_cast<unsigned char>(html[p]))) {
        size_t ns = p;
        while (p < n && !std::isspace(static_cast<unsigned char>(html[p])) &&
               html[p] != '>' && html[p] != '/') {
          ++p;
        }
        HtmlToken t;
        t.kind = HtmlToken::Kind::EndTag;
        t.name = ToLowerAscii(html.substr(ns, p - ns));
        size_t gt = html.find('>', p);
        pos = (gt == std::string_view::npos) ? n : gt + 1;
        tokens.push_back(std::move(t));
        continue;
      }
      size_t gt = html.find('>', pos + 2);
      pos = (gt == std::string_view::npos) ? n : gt + 1;
      continue;
    }

    // Открывающий тег <tag attr="val" ...>
    if (std::isalpha(static_cast<unsigned char>(html[pos + 1]))) {
      size_t p = pos + 1;
      size_t ns = p;
      while (p < n && !std::isspace(static_cast<unsigned char>(html[p])) &&
             html[p] != '>' && html[p] != '/') {
        ++p;
      }
      HtmlToken t;
      t.kind = HtmlToken::Kind::StartTag;
      t.name = ToLowerAscii(html.substr(ns, p - ns));

      // Разбор атрибутов.
      while (p < n) {
        while (p < n && std::isspace(static_cast<unsigned char>(html[p]))) ++p;
        if (p >= n) break;
        if (html[p] == '>') {
          ++p;
          break;
        }
        if (html[p] == '/') {
          if (p + 1 < n && html[p + 1] == '>') {
            t.selfClosing = true;
            p += 2;
            break;
          }
          ++p;
          continue;
        }
        size_t as = p;
        while (p < n && !std::isspace(static_cast<unsigned char>(html[p])) &&
               html[p] != '=' && html[p] != '>' && html[p] != '/') {
          ++p;
        }
        std::string attrName = ToLowerAscii(html.substr(as, p - as));
        std::string attrVal;
        while (p < n && std::isspace(static_cast<unsigned char>(html[p]))) ++p;
        if (p < n && html[p] == '=') {
          ++p;
          while (p < n && std::isspace(static_cast<unsigned char>(html[p]))) ++p;
          if (p < n && (html[p] == '"' || html[p] == '\'')) {
            char q = html[p++];
            size_t vs = p;
            while (p < n && html[p] != q) ++p;
            attrVal = DecodeHtmlEntities(html.substr(vs, p - vs), true);
            if (p < n) ++p;
          } else {
            size_t vs = p;
            while (p < n && !std::isspace(static_cast<unsigned char>(html[p])) &&
                   html[p] != '>') {
              ++p;
            }
            attrVal = DecodeHtmlEntities(html.substr(vs, p - vs), true);
          }
        }
        if (!attrName.empty()) {
          // Сохраняем только первое вхождение дубликата атрибута (WHATWG §13.2.5.33).
          bool dup = false;
          for (const auto& [k, _] : t.attributes) {
            if (k == attrName) {
              dup = true;
              break;
            }
          }
          if (!dup) t.attributes.emplace_back(std::move(attrName), std::move(attrVal));
        }
      }
      pos = p;

      std::string tagCopy = t.name;
      bool selfClosed = t.selfClosing;
      tokens.push_back(std::move(t));

      // Режимы RawText (<style>), RcData (<title>/<textarea>) и ScriptData (<script>).
      if (!selfClosed &&
          (tagCopy == "script" || IsRawTextTag(tagCopy) || IsRcDataTag(tagCopy))) {
        std::string closeNeedle = "</" + tagCopy;
        size_t search = pos;
        size_t closePos = std::string_view::npos;
        while (search < n) {
          size_t cand = html.find("</", search);
          if (cand == std::string_view::npos) break;
          if (cand + closeNeedle.size() <= n &&
              ToLowerAscii(html.substr(cand, closeNeedle.size())) == closeNeedle) {
            size_t after = cand + closeNeedle.size();
            if (after >= n || html[after] == '>' ||
                std::isspace(static_cast<unsigned char>(html[after])) ||
                html[after] == '/') {
              closePos = cand;
              break;
            }
          }
          search = cand + 2;
        }
        std::string_view rawContent =
            (closePos == std::string_view::npos)
                ? html.substr(pos)
                : html.substr(pos, closePos - pos);
        if (!rawContent.empty()) {
          emitText(IsRcDataTag(tagCopy) ? DecodeHtmlEntities(rawContent, false)
                                        : std::string(rawContent));
        }
        if (closePos == std::string_view::npos) {
          pos = n;
        } else {
          size_t gt = html.find('>', closePos);
          HtmlToken endTok;
          endTok.kind = HtmlToken::Kind::EndTag;
          endTok.name = tagCopy;
          tokens.push_back(std::move(endTok));
          pos = (gt == std::string_view::npos) ? n : gt + 1;
        }
      }
      continue;
    }

    // Одиночный '<' — обычный текст.
    emitText("<");
    ++pos;
  }

  HtmlToken eof;
  eof.kind = HtmlToken::Kind::EndOfFile;
  tokens.push_back(std::move(eof));
  return tokens;
}

//-----------------------------------------------------------------------------
// Построитель дерева HTML5 (WHATWG §13.2.6 / nsHtml5TreeBuilder)
//-----------------------------------------------------------------------------

namespace {

void BuildTreeFromTokens(const std::vector<HtmlToken>& tokens, Document& doc,
                         Node* fragmentRoot) {
  Element* htmlEl = nullptr;
  Element* headEl = nullptr;
  Element* bodyEl = nullptr;
  std::vector<Element*> openStack;
  bool inHead = false;

  auto ensureHtml = [&]() -> Element* {
    if (!htmlEl) {
      auto h = doc.createElement("html");
      htmlEl = static_cast<Element*>(doc.appendChild(std::move(h)));
      openStack.push_back(htmlEl);
    }
    return htmlEl;
  };
  auto ensureHead = [&]() -> Element* {
    ensureHtml();
    if (!headEl) {
      auto hd = doc.createElement("head");
      headEl = static_cast<Element*>(htmlEl->appendChild(std::move(hd)));
    }
    return headEl;
  };
  auto ensureBody = [&]() -> Element* {
    ensureHtml();
    ensureHead();
    if (!bodyEl) {
      auto bd = doc.createElement("body");
      bodyEl = static_cast<Element*>(htmlEl->appendChild(std::move(bd)));
      // Удаляем head из стека, если он там ещё был.
      while (openStack.size() > 1 && openStack.back() == headEl) {
        openStack.pop_back();
      }
      openStack.push_back(bodyEl);
      inHead = false;
    }
    return bodyEl;
  };

  auto currentParent = [&]() -> Node* {
    if (fragmentRoot) {
      return openStack.empty() ? fragmentRoot : static_cast<Node*>(openStack.back());
    }
    if (openStack.empty()) return ensureBody();
    return openStack.back();
  };

  auto popIfTop = [&](std::string_view tag) {
    if (!openStack.empty() && openStack.back()->localName() == tag) {
      openStack.pop_back();
    }
  };

  auto hasInScope = [&](std::string_view tag) -> bool {
    for (size_t i = openStack.size(); i > 0; --i) {
      const auto& t = openStack[i - 1]->localName();
      if (t == tag) return true;
      if (t == "table" || t == "html" || t == "template") break;
    }
    return false;
  };

  for (const auto& tok : tokens) {
    switch (tok.kind) {
      case HtmlToken::Kind::EndOfFile:
        break;
      case HtmlToken::Kind::Doctype:
        if (!fragmentRoot) {
          doc.appendChild(std::make_unique<DocumentType>(tok.name, "", "", &doc));
        }
        break;
      case HtmlToken::Kind::Comment:
        currentParent()->appendChild(doc.createComment(tok.data));
        break;
      case HtmlToken::Kind::Character: {
        // Пробельные символы до <body> не создают пустой <body>.
        bool allWs = std::all_of(tok.data.begin(), tok.data.end(), [](unsigned char c) {
          return std::isspace(c) != 0;
        });
        if (!fragmentRoot && !bodyEl && !inHead && allWs) break;
        if (!fragmentRoot && !inHead && !bodyEl) ensureBody();
        Node* p = currentParent();
        if (p->lastChild() && p->lastChild()->nodeType() == NodeType::Text) {
          auto* txt = static_cast<Text*>(p->lastChild());
          txt->setData(txt->data() + tok.data);
        } else {
          p->appendChild(doc.createTextNode(tok.data));
        }
        break;
      }
      case HtmlToken::Kind::StartTag: {
        const std::string& tag = tok.name;
        if (!fragmentRoot) {
          if (tag == "html") {
            Element* h = ensureHtml();
            for (const auto& [k, v] : tok.attributes) {
              if (!h->hasAttribute(k)) h->setAttribute(k, v);
            }
            break;
          }
          if (tag == "head") {
            if (!headEl) {
              ensureHead();
              openStack.push_back(headEl);
              inHead = true;
            }
            break;
          }
          if (tag == "body") {
            Element* b = ensureBody();
            for (const auto& [k, v] : tok.attributes) {
              if (!b->hasAttribute(k)) b->setAttribute(k, v);
            }
            break;
          }
          if (!bodyEl && !inHead && IsHeadOnlyTag(tag)) {
            ensureHead();
            openStack.push_back(headEl);
            inHead = true;
          } else if (inHead && !IsHeadOnlyTag(tag) && tag != "script") {
            ensureBody();
          } else if (!bodyEl && !inHead) {
            ensureBody();
          }
        }

        // Неявное закрытие тегов по правилам WHATWG HTML5.
        if (ClosesParagraph(tag) && hasInScope("p")) {
          while (!openStack.empty() && openStack.back()->localName() != "p") {
            openStack.pop_back();
          }
          popIfTop("p");
        }
        if (tag == "li") popIfTop("li");
        if (tag == "dt" || tag == "dd") {
          popIfTop("dt");
          popIfTop("dd");
        }
        if (tag == "td" || tag == "th") {
          popIfTop("td");
          popIfTop("th");
        }
        if (tag == "tr") {
          popIfTop("td");
          popIfTop("th");
          popIfTop("tr");
        }
        if (tag == "option") popIfTop("option");

        auto el = doc.createElement(tag);
        for (const auto& [k, v] : tok.attributes) {
          el->setAttribute(k, v);
        }
        Element* raw = static_cast<Element*>(currentParent()->appendChild(std::move(el)));
        if (!tok.selfClosing && !IsVoidTag(tag)) {
          openStack.push_back(raw);
        }
        break;
      }
      case HtmlToken::Kind::EndTag: {
        const std::string& tag = tok.name;
        if (!fragmentRoot && tag == "head") {
          while (!openStack.empty() && openStack.back() != htmlEl) {
            bool wasHead = (openStack.back() == headEl);
            openStack.pop_back();
            if (wasHead) break;
          }
          inHead = false;
          break;
        }
        if (!fragmentRoot && (tag == "body" || tag == "html")) {
          break;
        }
        // Поиск открытого элемента в стеке (с восстановлением перекрещённых formatting-тегов).
        size_t matchIdx = openStack.size();
        for (size_t i = openStack.size(); i > 0; --i) {
          if (openStack[i - 1]->localName() == tag) {
            matchIdx = i - 1;
            break;
          }
        }
        if (matchIdx < openStack.size()) {
          // Если внутри закрываемого formatting-тега остались открытые formatting-теги,
          // запомним их для реконструкции (упрощённый Adoption Agency Algorithm).
          std::vector<std::string> reopenTags;
          if (IsFormattingTag(tag)) {
            for (size_t k = matchIdx + 1; k < openStack.size(); ++k) {
              if (IsFormattingTag(openStack[k]->localName())) {
                reopenTags.push_back(openStack[k]->localName());
              }
            }
          }
          openStack.resize(matchIdx);
          for (const auto& rt : reopenTags) {
            auto cloned = doc.createElement(rt);
            Element* raw =
                static_cast<Element*>(currentParent()->appendChild(std::move(cloned)));
            openStack.push_back(raw);
          }
        }
        break;
      }
    }
  }

  if (!fragmentRoot) {
    ensureBody();
  }
}

}  // namespace

std::unique_ptr<Document> ParseHtmlDocument(std::string_view html,
                                            std::string_view url) {
  auto doc = std::make_unique<Document>();
  doc->url.assign(url);
  auto tokens = TokenizeHtml(html);
  BuildTreeFromTokens(tokens, *doc, nullptr);
  return doc;
}

std::vector<std::unique_ptr<Node>> ParseHtmlFragment(std::string_view html,
                                                     Document* owner) {
  Document tempDoc;
  Document& targetDoc = owner ? *owner : tempDoc;
  DocumentFragment frag(&targetDoc);
  auto tokens = TokenizeHtml(html);
  BuildTreeFromTokens(tokens, targetDoc, &frag);

  std::vector<std::unique_ptr<Node>> out;
  while (frag.firstChild()) {
    out.push_back(frag.removeChild(frag.firstChild()));
  }
  return out;
}

std::string SerializeHtml(const Node& node, bool includeSelf) {
  std::string out;
  auto walk = [&](auto& self, const Node& n, bool emitSelf) -> void {
    switch (n.nodeType()) {
      case NodeType::Document:
      case NodeType::DocumentFragment:
        for (const auto& ch : n.childNodes()) self(self, *ch, true);
        break;
      case NodeType::DocumentType: {
        const auto& dt = static_cast<const DocumentType&>(n);
        out.append("<!DOCTYPE ");
        out.append(dt.name());
        out.push_back('>');
        break;
      }
      case NodeType::Text: {
        const auto& t = static_cast<const Text&>(n);
        bool rawParent = false;
        if (n.parentElement()) {
          const auto& pt = n.parentElement()->localName();
          rawParent = (pt == "style" || pt == "script");
        }
        out.append(rawParent ? t.data() : EscapeHtmlText(t.data()));
        break;
      }
      case NodeType::Comment: {
        const auto& c = static_cast<const Comment&>(n);
        out.append("<!--");
        out.append(c.data());
        out.append("-->");
        break;
      }
      case NodeType::Element: {
        const auto& el = static_cast<const Element&>(n);
        if (emitSelf) {
          out.push_back('<');
          out.append(el.localName());
          // Детерминированный порядок атрибутов по имени.
          std::vector<std::pair<std::string, std::string>> attrs(
              el.attributes().begin(), el.attributes().end());
          std::sort(attrs.begin(), attrs.end(),
                    [](const auto& a, const auto& b) { return a.first < b.first; });
          for (const auto& [k, v] : attrs) {
            out.push_back(' ');
            out.append(k);
            out.append("=\"");
            out.append(EscapeHtmlAttribute(v));
            out.push_back('"');
          }
          out.push_back('>');
          if (IsVoidTag(el.localName())) return;
        }
        for (const auto& ch : el.childNodes()) self(self, *ch, true);
        if (emitSelf) {
          out.append("</");
          out.append(el.localName());
          out.push_back('>');
        }
        break;
      }
    }
  };
  walk(walk, node, includeSelf);
  return out;
}

}  // namespace dom
