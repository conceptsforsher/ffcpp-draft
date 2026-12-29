/* MPL 2.0 - dom/a11y_tree
 *
 * Дерево доступности (Accessibility Tree, архитектурный перевод
 * accessible/generic/Accessible.cpp и accessible/html/ из Mozilla Firefox):
 *   - Автоматический маппинг HTML5-элементов в ARIA-роли (W3C HTML-AAM)
 *   - Переопределение роли через явный атрибут role="..."
 *   - Вычисление Accessible Name согласно W3C AccName 1.2
 *     (aria-labelledby > aria-label > <label for> > alt > текст потомков > title > placeholder)
 *   - Извлечение состояний и свойств (disabled, checked, expanded, selected,
 *     pressed, required, readonly, focusable, heading level, value range)
 *   - Фильтрация скрытых узлов (aria-hidden="true", hidden, display: none, visibility: hidden)
 *   - Поиск по роли/имени и сериализация в JSON для DevTools Accessibility Inspector
 */
#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "dom/dom.hpp"

namespace dom::a11y {

enum class AriaRole : uint8_t {
  Document = 0,
  Generic,
  Banner,
  Navigation,
  Main,
  ContentInfo,
  Complementary,
  Region,
  Article,
  Heading,
  Paragraph,
  Link,
  Button,
  TextBox,
  CheckBox,
  Radio,
  ComboBox,
  Slider,
  SpinButton,
  Image,
  List,
  ListItem,
  Table,
  Row,
  ColumnHeader,
  RowHeader,
  Cell,
  Form,
  Dialog,
  Alert,
  ProgressBar,
  StaticText,
  Presentation,
};

struct A11yStates {
  bool focusable{false};
  bool disabled{false};
  bool checked{false};
  bool expanded{false};
  bool hasExpanded{false};
  bool selected{false};
  bool pressed{false};
  bool required{false};
  bool readOnly{false};
  bool hidden{false};
  int headingLevel{0};  // 1..6 для Heading
  std::optional<double> valueMin;
  std::optional<double> valueMax;
  std::optional<double> valueNow;
};

struct AccessibleNode {
  AriaRole role{AriaRole::Generic};
  std::string roleName;
  std::string name;
  std::string description;
  std::string value;
  A11yStates states{};
  const dom::Node* domNode{nullptr};
  std::vector<std::unique_ptr<AccessibleNode>> children;

  // Рекурсивный поиск всех узлов с указанной ролью.
  std::vector<const AccessibleNode*> findByRole(AriaRole r) const;

  // Рекурсивный поиск первого узла по точному имени.
  const AccessibleNode* findByName(std::string_view targetName) const;

  // Подсчёт всех узлов в поддереве доступности.
  size_t nodeCount() const noexcept;

  // Сериализация дерева доступности в JSON (для DevTools / тестовых снимков).
  std::string toJson() const;
};

// Строковое имя ARIA-роли ("button", "link", "heading", ...).
std::string AriaRoleToString(AriaRole role);

// Разбор явного значения атрибута role="...".
std::optional<AriaRole> ParseAriaRole(std::string_view roleAttr);

// Определение неявной роли HTML5-элемента (HTML-AAM).
AriaRole ImplicitHtmlRole(const dom::Element& el);

// Вычисление Accessible Name по W3C AccName 1.2.
std::string ComputeAccessibleName(const dom::Element& el, const dom::Document& doc);

// Построение полного дерева доступности документа.
std::unique_ptr<AccessibleNode> BuildAccessibilityTree(const dom::Document& doc);

}  // namespace dom::a11y
