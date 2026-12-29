/* MPL 2.0 - style/stylesheets/import_rule
 *
 * Правило @import (перевод servo/components/style/stylesheets/import_rule.rs).
 */
#pragma once

#include <cctype>
#include <string>
#include <string_view>

namespace style::stylesheets {

class ImportRule {
 public:
  void set_url(std::string_view raw) {
    while (!raw.empty() && std::isspace(static_cast<unsigned char>(raw.front())))
      raw.remove_prefix(1);
    while (!raw.empty() && std::isspace(static_cast<unsigned char>(raw.back())))
      raw.remove_suffix(1);

    // Извлекаем URL из url("..."), url('...'), url(...) или "..." / '...'.
    std::string s(raw);
    if (s.size() >= 5 &&
        (s[0] == 'u' || s[0] == 'U') &&
        (s[1] == 'r' || s[1] == 'R') &&
        (s[2] == 'l' || s[2] == 'L') &&
        s[3] == '(' && s.back() == ')') {
      s = s.substr(4, s.size() - 5);
      while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front())))
        s.erase(s.begin());
      while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back())))
        s.pop_back();
    }
    if (s.size() >= 2 &&
        ((s.front() == '"' && s.back() == '"') ||
         (s.front() == '\'' && s.back() == '\''))) {
      s = s.substr(1, s.size() - 2);
    }
    mUrl = std::move(s);
  }

  const std::string& url() const noexcept { return mUrl; }
  void set_media(std::string_view m) { mMedia.assign(m); }
  const std::string& media() const noexcept { return mMedia; }
  void set_layer(std::string_view l) { mLayer.assign(l); }
  const std::string& layer() const noexcept { return mLayer; }

 private:
  std::string mUrl;
  std::string mMedia;
  std::string mLayer;
};

}  // namespace style::stylesheets
