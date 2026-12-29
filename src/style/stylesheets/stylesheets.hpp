/* MPL 2.0 - style/stylesheets/stylesheets
 *
 * Рекурсивный парсер таблиц стилей CSS3 (перевод servo/components/style/stylesheets/).
 * Поддерживает StyleRule, @media, @supports, @layer (block + statement),
 * @container, @keyframes, @font-face, @import и CSS Nesting (&).
 */
#pragma once

#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "style/queries/queries.hpp"
#include "style/stylesheets/container_rule.hpp"
#include "style/stylesheets/font_face_rule.hpp"
#include "style/stylesheets/import_rule.hpp"
#include "style/stylesheets/keyframes_rule.hpp"
#include "style/stylesheets/layer_rule.hpp"
#include "style/stylesheets/media_rule.hpp"
#include "style/stylesheets/style_rule.hpp"

namespace style::stylesheets {

enum class Origin : uint8_t {
  UserAgent = 0,
  User,
  Author,
};

class Stylesheet {
 public:
  Origin origin{Origin::Author};
  std::vector<StyleRule> style_rules;
  std::vector<MediaRule> media_rules;
  std::vector<LayerRule> layer_rules;
  std::vector<ContainerRule> container_rules;
  std::vector<KeyframesRule> keyframes_rules;
  std::vector<FontFaceRule> font_face_rules;
  std::vector<ImportRule> import_rules;
  // Порядок объявленных слоёв @layer (для вычисления приоритета каскада).
  std::vector<std::string> layer_order;

  static std::shared_ptr<Stylesheet> parse(std::string_view css_text,
                                           Origin orig = Origin::Author);

 private:
  static void ParseBlock(std::string_view css, Stylesheet& sheet,
                         const std::string& activeLayer,
                         std::vector<StyleRule>* targetRules,
                         uint32_t& sourceOrder);
};

}  // namespace style::stylesheets
