/* MPL 2.0 - dom/a11y_tree
 *
 * Реализация дерева доступности (W3C HTML-AAM + AccName 1.2).
 */
#include "dom/a11y_tree.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <sstream>

namespace dom::a11y {

namespace {

std::string ToLowerAscii(std::string_view s) {
  std::string out;
  out.reserve(s.size());
  for (unsigned char c : s) out.push_back(static_cast<char>(std::tolower(c)));
  return out;
}

std::string CollapseSpaces(std::string_view s) {
  std::string out;
  out.reserve(s.size());
  bool prevSpace = true;
  for (unsigned char c : s) {
    if (std::isspace(c)) {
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

std::string EscapeJson(std::string_view s) {
  std::string out;
  out.reserve(s.size() + 8);
  for (char c : s) {
    switch (c) {
      case '"': out += "\\\""; break;
      case '\\': out += "\\\\"; break;
      case '\n': out += "\\n"; break;
      case '\r': out += "\\r"; break;
      case '\t': out += "\\t"; break;
      default: out.push_back(c); break;
    }
  }
  return out;
}

bool IsElementHiddenFromA11y(const dom::Element& el) {
  const std::string& tag = el.localName();
  if (tag == "head" || tag == "style" || tag == "script" || tag == "meta" ||
      tag == "link" || tag == "title" || tag == "template" || tag == "noscript") {
    return true;
  }
  if (el.hasAttribute("hidden")) return true;
  if (ToLowerAscii(el.getAttribute("aria-hidden")) == "true") return true;
  if (el.computedStyle.display == style::values::specified::Display::None) {
    return true;
  }
  if (el.computedStyle.visibility == style::values::specified::Visibility::Hidden) {
    return true;
  }
  return false;
}

std::string CollectVisibleText(const dom::Node& node) {
  if (node.nodeType() == dom::NodeType::Text) {
    return static_cast<const dom::Text&>(node).data();
  }
  if (node.nodeType() == dom::NodeType::Element) {
    const auto& el = static_cast<const dom::Element&>(node);
    if (IsElementHiddenFromA11y(el)) return "";
    if (el.localName() == "img") {
      return el.getAttribute("alt");
    }
  }
  std::string acc;
  for (const auto& ch : node.childNodes()) {
    std::string part = CollectVisibleText(*ch);
    if (!part.empty()) {
      if (!acc.empty()) acc.push_back(' ');
      acc += part;
    }
  }
  return CollapseSpaces(acc);
}

std::string ResolveIdsText(std::string_view idList, const dom::Document& doc) {
  std::string res;
  size_t i = 0;
  auto* mutDoc = const_cast<dom::Document*>(&doc);
  while (i < idList.size()) {
    while (i < idList.size() && std::isspace(static_cast<unsigned char>(idList[i]))) ++i;
    size_t st = i;
    while (i < idList.size() && !std::isspace(static_cast<unsigned char>(idList[i]))) ++i;
    if (i > st) {
      std::string id(idList.substr(st, i - st));
      if (dom::Element* ref = mutDoc->getElementById(id)) {
        std::string txt = CollectVisibleText(*ref);
        if (!txt.empty()) {
          if (!res.empty()) res.push_back(' ');
          res += txt;
        }
      }
    }
  }
  return CollapseSpaces(res);
}

std::string FindLabelForElement(const dom::Element& el, const dom::Document& doc) {
  std::string id = el.id();
  if (id.empty()) return "";
  auto* mutDoc = const_cast<dom::Document*>(&doc);
  for (dom::Element* lbl : mutDoc->getElementsByTagName("label")) {
    if (lbl->getAttribute("for") == id) {
      std::string txt = CollectVisibleText(*lbl);
      if (!txt.empty()) return txt;
    }
  }
  return "";
}

bool IsSemanticallySignificant(AriaRole r) noexcept {
  return r != AriaRole::Generic && r != AriaRole::Presentation;
}

void BuildChildNodes(const dom::Node& domNode, const dom::Document& doc,
                     AccessibleNode& parentA11y) {
  for (const auto& ch : domNode.childNodes()) {
    if (ch->nodeType() == dom::NodeType::Text) {
      std::string text = CollapseSpaces(static_cast<const dom::Text&>(*ch).data());
      if (text.empty()) continue;
      // Не дублируем статический текст, если имя родительской кнопки/ссылки уже совпадает
      if ((parentA11y.role == AriaRole::Button ||
           parentA11y.role == AriaRole::Link ||
           parentA11y.role == AriaRole::Heading) &&
          parentA11y.name == text) {
        continue;
      }
      auto txtNode = std::make_unique<AccessibleNode>();
      txtNode->role = AriaRole::StaticText;
      txtNode->roleName = AriaRoleToString(AriaRole::StaticText);
      txtNode->name = std::move(text);
      txtNode->domNode = ch.get();
      parentA11y.children.push_back(std::move(txtNode));
      continue;
    }

    if (ch->nodeType() != dom::NodeType::Element) continue;
    const auto& el = static_cast<const dom::Element&>(*ch);
    if (IsElementHiddenFromA11y(el)) continue;

    AriaRole role = ImplicitHtmlRole(el);
    if (el.hasAttribute("role")) {
      if (auto explicitRole = ParseAriaRole(el.getAttribute("role"))) {
        role = *explicitRole;
      }
    }

    // Прозрачный контейнер (presentation/none или generic без имени и фокусируемости)
    bool hasExplicitName = el.hasAttribute("aria-label") || el.hasAttribute("aria-labelledby");
    bool hasTabIndex = el.hasAttribute("tabindex");
    if (role == AriaRole::Presentation ||
        (role == AriaRole::Generic && !hasExplicitName && !hasTabIndex)) {
      BuildChildNodes(el, doc, parentA11y);
      continue;
    }

    auto node = std::make_unique<AccessibleNode>();
    node->role = role;
    node->roleName = AriaRoleToString(role);
    node->domNode = &el;
    node->name = ComputeAccessibleName(el, doc);
    if (el.hasAttribute("aria-describedby")) {
      node->description = ResolveIdsText(el.getAttribute("aria-describedby"), doc);
    } else if (el.hasAttribute("aria-description")) {
      node->description = CollapseSpaces(el.getAttribute("aria-description"));
    }

    // Состояния и свойства ARIA / HTML
    auto& st = node->states;
    st.disabled = el.hasAttribute("disabled") ||
                  ToLowerAscii(el.getAttribute("aria-disabled")) == "true";
    st.required = el.hasAttribute("required") ||
                  ToLowerAscii(el.getAttribute("aria-required")) == "true";
    st.readOnly = el.hasAttribute("readonly") ||
                  ToLowerAscii(el.getAttribute("aria-readonly")) == "true";
    st.checked = el.checked || el.hasAttribute("checked") ||
                 ToLowerAscii(el.getAttribute("aria-checked")) == "true";
    st.selected = ToLowerAscii(el.getAttribute("aria-selected")) == "true";
    st.pressed = ToLowerAscii(el.getAttribute("aria-pressed")) == "true";
    if (el.hasAttribute("aria-expanded")) {
      st.hasExpanded = true;
      st.expanded = ToLowerAscii(el.getAttribute("aria-expanded")) == "true";
    }
    st.focusable = !st.disabled &&
                   (hasTabIndex || role == AriaRole::Button ||
                    role == AriaRole::Link || role == AriaRole::TextBox ||
                    role == AriaRole::CheckBox || role == AriaRole::Radio ||
                    role == AriaRole::ComboBox || role == AriaRole::Slider);

    if (role == AriaRole::Heading) {
      if (el.hasAttribute("aria-level")) {
        st.headingLevel = std::atoi(el.getAttribute("aria-level").c_str());
      } else if (el.localName().size() == 2 && el.localName()[0] == 'h' &&
                 el.localName()[1] >= '1' && el.localName()[1] <= '6') {
        st.headingLevel = el.localName()[1] - '0';
      } else {
        st.headingLevel = 2;
      }
    }

    if (el.localName() == "input" || el.localName() == "textarea") {
      node->value = !el.inputValue.empty() ? el.inputValue : el.getAttribute("value");
    }
    if (el.hasAttribute("aria-valuemin")) {
      st.valueMin = std::strtod(el.getAttribute("aria-valuemin").c_str(), nullptr);
    } else if (el.hasAttribute("min")) {
      st.valueMin = std::strtod(el.getAttribute("min").c_str(), nullptr);
    }
    if (el.hasAttribute("aria-valuemax")) {
      st.valueMax = std::strtod(el.getAttribute("aria-valuemax").c_str(), nullptr);
    } else if (el.hasAttribute("max")) {
      st.valueMax = std::strtod(el.getAttribute("max").c_str(), nullptr);
    }
    if (el.hasAttribute("aria-valuenow")) {
      st.valueNow = std::strtod(el.getAttribute("aria-valuenow").c_str(), nullptr);
    } else if (el.localName() == "progress" && el.hasAttribute("value")) {
      st.valueNow = std::strtod(el.getAttribute("value").c_str(), nullptr);
    }

    // Рекурсивно обходим потомков (кроме листовых ролей вроде img/input)
    if (role != AriaRole::Image && el.localName() != "input") {
      BuildChildNodes(el, doc, *node);
    }

    if (IsSemanticallySignificant(role) || !node->name.empty() || !node->children.empty()) {
      parentA11y.children.push_back(std::move(node));
    }
  }
}

}  // namespace

std::string AriaRoleToString(AriaRole role) {
  switch (role) {
    case AriaRole::Document: return "document";
    case AriaRole::Generic: return "generic";
    case AriaRole::Banner: return "banner";
    case AriaRole::Navigation: return "navigation";
    case AriaRole::Main: return "main";
    case AriaRole::ContentInfo: return "contentinfo";
    case AriaRole::Complementary: return "complementary";
    case AriaRole::Region: return "region";
    case AriaRole::Article: return "article";
    case AriaRole::Heading: return "heading";
    case AriaRole::Paragraph: return "paragraph";
    case AriaRole::Link: return "link";
    case AriaRole::Button: return "button";
    case AriaRole::TextBox: return "textbox";
    case AriaRole::CheckBox: return "checkbox";
    case AriaRole::Radio: return "radio";
    case AriaRole::ComboBox: return "combobox";
    case AriaRole::Slider: return "slider";
    case AriaRole::SpinButton: return "spinbutton";
    case AriaRole::Image: return "img";
    case AriaRole::List: return "list";
    case AriaRole::ListItem: return "listitem";
    case AriaRole::Table: return "table";
    case AriaRole::Row: return "row";
    case AriaRole::ColumnHeader: return "columnheader";
    case AriaRole::RowHeader: return "rowheader";
    case AriaRole::Cell: return "cell";
    case AriaRole::Form: return "form";
    case AriaRole::Dialog: return "dialog";
    case AriaRole::Alert: return "alert";
    case AriaRole::ProgressBar: return "progressbar";
    case AriaRole::StaticText: return "text";
    case AriaRole::Presentation: return "presentation";
  }
  return "generic";
}

std::optional<AriaRole> ParseAriaRole(std::string_view roleAttr) {
  // Согласно ARIA 1.2 атрибут role может содержать список ролей через пробел (берётся первая валидная)
  size_t i = 0;
  while (i < roleAttr.size()) {
    while (i < roleAttr.size() && std::isspace(static_cast<unsigned char>(roleAttr[i]))) ++i;
    size_t st = i;
    while (i < roleAttr.size() && !std::isspace(static_cast<unsigned char>(roleAttr[i]))) ++i;
    if (i == st) break;
    std::string r = ToLowerAscii(roleAttr.substr(st, i - st));
    if (r == "document") return AriaRole::Document;
    if (r == "banner") return AriaRole::Banner;
    if (r == "navigation") return AriaRole::Navigation;
    if (r == "main") return AriaRole::Main;
    if (r == "contentinfo") return AriaRole::ContentInfo;
    if (r == "complementary") return AriaRole::Complementary;
    if (r == "region") return AriaRole::Region;
    if (r == "article") return AriaRole::Article;
    if (r == "heading") return AriaRole::Heading;
    if (r == "paragraph") return AriaRole::Paragraph;
    if (r == "link") return AriaRole::Link;
    if (r == "button") return AriaRole::Button;
    if (r == "textbox" || r == "searchbox") return AriaRole::TextBox;
    if (r == "checkbox" || r == "switch") return AriaRole::CheckBox;
    if (r == "radio") return AriaRole::Radio;
    if (r == "combobox") return AriaRole::ComboBox;
    if (r == "slider") return AriaRole::Slider;
    if (r == "spinbutton") return AriaRole::SpinButton;
    if (r == "img") return AriaRole::Image;
    if (r == "list") return AriaRole::List;
    if (r == "listitem") return AriaRole::ListItem;
    if (r == "table" || r == "grid") return AriaRole::Table;
    if (r == "row") return AriaRole::Row;
    if (r == "columnheader") return AriaRole::ColumnHeader;
    if (r == "rowheader") return AriaRole::RowHeader;
    if (r == "cell" || r == "gridcell") return AriaRole::Cell;
    if (r == "form") return AriaRole::Form;
    if (r == "dialog" || r == "alertdialog") return AriaRole::Dialog;
    if (r == "alert") return AriaRole::Alert;
    if (r == "progressbar") return AriaRole::ProgressBar;
    if (r == "presentation" || r == "none") return AriaRole::Presentation;
  }
  return std::nullopt;
}

AriaRole ImplicitHtmlRole(const dom::Element& el) {
  const std::string& tag = el.localName();
  if (tag == "header") return AriaRole::Banner;
  if (tag == "nav") return AriaRole::Navigation;
  if (tag == "main") return AriaRole::Main;
  if (tag == "footer") return AriaRole::ContentInfo;
  if (tag == "aside") return AriaRole::Complementary;
  if (tag == "article") return AriaRole::Article;
  if (tag == "section") {
    return (el.hasAttribute("aria-label") || el.hasAttribute("aria-labelledby"))
               ? AriaRole::Region
               : AriaRole::Generic;
  }
  if (tag.size() == 2 && tag[0] == 'h' && tag[1] >= '1' && tag[1] <= '6') {
    return AriaRole::Heading;
  }
  if (tag == "p") return AriaRole::Paragraph;
  if (tag == "a") return el.hasAttribute("href") ? AriaRole::Link : AriaRole::Generic;
  if (tag == "button") return AriaRole::Button;
  if (tag == "textarea") return AriaRole::TextBox;
  if (tag == "select") return AriaRole::ComboBox;
  if (tag == "input") {
    std::string type = ToLowerAscii(el.getAttribute("type"));
    if (type == "checkbox") return AriaRole::CheckBox;
    if (type == "radio") return AriaRole::Radio;
    if (type == "button" || type == "submit" || type == "reset") return AriaRole::Button;
    if (type == "range") return AriaRole::Slider;
    if (type == "number") return AriaRole::SpinButton;
    if (type == "hidden") return AriaRole::Presentation;
    return AriaRole::TextBox;
  }
  if (tag == "img") {
    // Согласно HTML-AAM: <img alt=""> имеет неявную роль presentation
    if (el.hasAttribute("alt") && el.getAttribute("alt").empty()) {
      return AriaRole::Presentation;
    }
    return AriaRole::Image;
  }
  if (tag == "ul" || tag == "ol") return AriaRole::List;
  if (tag == "li") return AriaRole::ListItem;
  if (tag == "table") return AriaRole::Table;
  if (tag == "tr") return AriaRole::Row;
  if (tag == "th") {
    return ToLowerAscii(el.getAttribute("scope")) == "row"
               ? AriaRole::RowHeader
               : AriaRole::ColumnHeader;
  }
  if (tag == "td") return AriaRole::Cell;
  if (tag == "form") return AriaRole::Form;
  if (tag == "dialog") return AriaRole::Dialog;
  if (tag == "progress") return AriaRole::ProgressBar;
  return AriaRole::Generic;
}

std::string ComputeAccessibleName(const dom::Element& el, const dom::Document& doc) {
  // 1. aria-labelledby (высший приоритет по W3C AccName 1.2)
  if (el.hasAttribute("aria-labelledby")) {
    std::string fromIds = ResolveIdsText(el.getAttribute("aria-labelledby"), doc);
    if (!fromIds.empty()) return fromIds;
  }
  // 2. aria-label
  if (el.hasAttribute("aria-label")) {
    std::string lbl = CollapseSpaces(el.getAttribute("aria-label"));
    if (!lbl.empty()) return lbl;
  }
  // 3. Связанный элемент <label for="id"> для контролов формы
  if (el.localName() == "input" || el.localName() == "textarea" ||
      el.localName() == "select") {
    std::string forLabel = FindLabelForElement(el, doc);
    if (!forLabel.empty()) return forLabel;
    if (el.localName() == "input") {
      std::string type = ToLowerAscii(el.getAttribute("type"));
      if ((type == "button" || type == "submit" || type == "reset") &&
          el.hasAttribute("value")) {
        return CollapseSpaces(el.getAttribute("value"));
      }
    }
  }
  // 4. Атрибут alt для <img>
  if (el.localName() == "img" && el.hasAttribute("alt")) {
    return CollapseSpaces(el.getAttribute("alt"));
  }
  // 5. Видимое текстовое содержимое потомков для кнопок, ссылок, заголовков, пунктов списка, ячеек
  AriaRole r = ImplicitHtmlRole(el);
  if (el.hasAttribute("role")) {
    if (auto pr = ParseAriaRole(el.getAttribute("role"))) r = *pr;
  }
  if (r == AriaRole::Button || r == AriaRole::Link || r == AriaRole::Heading ||
      r == AriaRole::ColumnHeader || r == AriaRole::RowHeader ||
      r == AriaRole::Cell || r == AriaRole::Alert) {
    std::string inner = CollectVisibleText(el);
    if (!inner.empty()) return inner;
  }
  // 6. Запасные атрибуты title / placeholder
  if (el.hasAttribute("title")) {
    std::string t = CollapseSpaces(el.getAttribute("title"));
    if (!t.empty()) return t;
  }
  if (el.hasAttribute("placeholder")) {
    std::string p = CollapseSpaces(el.getAttribute("placeholder"));
    if (!p.empty()) return p;
  }
  return "";
}

std::vector<const AccessibleNode*> AccessibleNode::findByRole(AriaRole r) const {
  std::vector<const AccessibleNode*> out;
  auto dfs = [&](auto& self, const AccessibleNode& cur) -> void {
    if (cur.role == r) out.push_back(&cur);
    for (const auto& ch : cur.children) self(self, *ch);
  };
  dfs(dfs, *this);
  return out;
}

const AccessibleNode* AccessibleNode::findByName(std::string_view targetName) const {
  if (name == targetName) return this;
  for (const auto& ch : children) {
    if (const auto* hit = ch->findByName(targetName)) return hit;
  }
  return nullptr;
}

size_t AccessibleNode::nodeCount() const noexcept {
  size_t total = 1;
  for (const auto& ch : children) total += ch->nodeCount();
  return total;
}

std::string AccessibleNode::toJson() const {
  std::ostringstream oss;
  oss << "{\"role\":\"" << EscapeJson(roleName) << "\"";
  if (!name.empty()) oss << ",\"name\":\"" << EscapeJson(name) << "\"";
  if (!description.empty()) {
    oss << ",\"description\":\"" << EscapeJson(description) << "\"";
  }
  if (!value.empty()) oss << ",\"value\":\"" << EscapeJson(value) << "\"";
  if (states.headingLevel > 0) oss << ",\"level\":" << states.headingLevel;
  if (states.disabled) oss << ",\"disabled\":true";
  if (states.checked) oss << ",\"checked\":true";
  if (states.hasExpanded) {
    oss << ",\"expanded\":" << (states.expanded ? "true" : "false");
  }
  if (states.focusable) oss << ",\"focusable\":true";
  if (!children.empty()) {
    oss << ",\"children\":[";
    for (size_t i = 0; i < children.size(); ++i) {
      if (i > 0) oss << ",";
      oss << children[i]->toJson();
    }
    oss << "]";
  }
  oss << "}";
  return oss.str();
}

std::unique_ptr<AccessibleNode> BuildAccessibilityTree(const dom::Document& doc) {
  auto root = std::make_unique<AccessibleNode>();
  root->role = AriaRole::Document;
  root->roleName = "document";
  root->name = CollapseSpaces(doc.title());
  root->domNode = &doc;

  const dom::Element* body = doc.body();
  if (body) {
    BuildChildNodes(*body, doc, *root);
  } else if (const dom::Element* docEl = doc.documentElement()) {
    BuildChildNodes(*docEl, doc, *root);
  }
  return root;
}

}  // namespace dom::a11y
