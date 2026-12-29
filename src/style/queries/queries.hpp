/* MPL 2.0 - style/queries
 *
 * Правило @supports (CSS Conditional Rules Level 3, перевод
 * servo/components/style/stylesheets/supports_rule.rs).
 */
#pragma once

#include <cctype>
#include <string>
#include <string_view>
#include <vector>

#include "style/properties/properties.hpp"

namespace style::queries {

enum class SupportsConditionType : uint8_t {
  Declaration = 0,
  Not,
  And,
  Or,
};

struct SupportsCondition {
  SupportsConditionType type{SupportsConditionType::Declaration};
  std::string property_name;
  std::string property_value;
  std::vector<SupportsCondition> children;

  bool evaluate() const {
    switch (type) {
      case SupportsConditionType::Declaration: {
        if (property_name.empty()) return false;
        if (property_name.size() >= 2 && property_name[0] == '-' &&
            property_name[1] == '-') {
          return !property_value.empty();
        }
        return properties::property_from_name(property_name).has_value() &&
               !property_value.empty();
      }
      case SupportsConditionType::Not:
        return children.empty() ? false : !children[0].evaluate();
      case SupportsConditionType::And:
        for (const auto& c : children) {
          if (!c.evaluate()) return false;
        }
        return true;
      case SupportsConditionType::Or:
        for (const auto& c : children) {
          if (c.evaluate()) return true;
        }
        return false;
    }
    return false;
  }

  static SupportsCondition parse(std::string_view raw) {
    auto trim = [](std::string_view s) {
      while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front())))
        s.remove_prefix(1);
      while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back())))
        s.remove_suffix(1);
      return s;
    };
    raw = trim(raw);
    if (raw.size() >= 4 &&
        (raw[0] == 'n' || raw[0] == 'N') &&
        (raw[1] == 'o' || raw[1] == 'O') &&
        (raw[2] == 't' || raw[2] == 'T') &&
        std::isspace(static_cast<unsigned char>(raw[3]))) {
      SupportsCondition c;
      c.type = SupportsConditionType::Not;
      c.children.push_back(parse(raw.substr(4)));
      return c;
    }
    if (raw.size() >= 2 && raw.front() == '(' && raw.back() == ')') {
      raw = trim(raw.substr(1, raw.size() - 2));
    }
    SupportsCondition c;
    c.type = SupportsConditionType::Declaration;
    size_t colon = raw.find(':');
    if (colon != std::string_view::npos) {
      c.property_name = std::string(trim(raw.substr(0, colon)));
      c.property_value = std::string(trim(raw.substr(colon + 1)));
    }
    return c;
  }
};

}  // namespace style::queries
