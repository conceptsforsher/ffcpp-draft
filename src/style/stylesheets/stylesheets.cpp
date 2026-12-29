/* MPL 2.0 - style/stylesheets/stylesheets
 *
 * Реализация рекурсивного парсера CSS3 с поддержкой at-правил и CSS Nesting.
 */
#include "style/stylesheets/stylesheets.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>

#include "style/cssparser/tokenizer.hpp"

namespace style::stylesheets {

namespace {

std::string Trim(std::string_view s) {
  while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front())))
    s.remove_prefix(1);
  while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back())))
    s.remove_suffix(1);
  return std::string(s);
}

std::string ToLower(std::string_view s) {
  std::string out;
  out.reserve(s.size());
  for (unsigned char c : s) out.push_back(static_cast<char>(std::tolower(c)));
  return out;
}

// Находит закрывающую '}' с учётом вложенности блоков и строковых литералов.
size_t FindMatchingBrace(std::string_view css, size_t openPos) {
  int depth = 1;
  char quote = 0;
  for (size_t i = openPos + 1; i < css.size(); ++i) {
    char c = css[i];
    if (quote) {
      if (c == '\\' && i + 1 < css.size()) ++i;
      else if (c == quote) quote = 0;
    } else if (c == '"' || c == '\'') {
      quote = c;
    } else if (c == '{') {
      ++depth;
    } else if (c == '}') {
      --depth;
      if (depth == 0) return i;
    }
  }
  return css.size();
}

void RegisterLayer(Stylesheet& sheet, const std::string& name) {
  if (name.empty()) return;
  if (std::find(sheet.layer_order.begin(), sheet.layer_order.end(), name) ==
      sheet.layer_order.end()) {
    sheet.layer_order.push_back(name);
  }
}

// Разворачивание вложенного селектора CSS Nesting (& -> parentSelector).
std::string CombineNestedSelector(const std::string& parentSel,
                                  const std::string& childSel) {
  std::string out;
  for (const auto& p : cssparser::SplitTopLevel(parentSel, ',')) {
    std::string pt = Trim(p);
    for (const auto& c : cssparser::SplitTopLevel(childSel, ',')) {
      std::string ct = Trim(c);
      if (pt.empty() || ct.empty()) continue;
      if (!out.empty()) out.append(", ");
      size_t amp = ct.find('&');
      if (amp != std::string::npos) {
        std::string replaced = ct;
        while ((amp = replaced.find('&')) != std::string::npos) {
          replaced.replace(amp, 1, pt);
        }
        out.append(replaced);
      } else {
        out.append(pt);
        out.push_back(' ');
        out.append(ct);
      }
    }
  }
  return out;
}

}  // namespace

std::shared_ptr<Stylesheet> Stylesheet::parse(std::string_view css_text,
                                              Origin orig) {
  auto sheet = std::make_shared<Stylesheet>();
  sheet->origin = orig;
  std::string clean = cssparser::StripComments(css_text);
  uint32_t order = 0;
  ParseBlock(clean, *sheet, "", &sheet->style_rules, order);
  return sheet;
}

void Stylesheet::ParseBlock(std::string_view css, Stylesheet& sheet,
                            const std::string& activeLayer,
                            std::vector<StyleRule>* targetRules,
                            uint32_t& sourceOrder) {
  size_t pos = 0;
  const size_t n = css.size();
  while (pos < n) {
    while (pos < n &&
           (std::isspace(static_cast<unsigned char>(css[pos])) ||
            css[pos] == ';')) {
      ++pos;
    }
    if (pos >= n) break;

    // Разбор at-правила (@media, @supports, @layer, @keyframes, @font-face, @container, @import).
    if (css[pos] == '@') {
      size_t nameStart = pos + 1;
      size_t p = nameStart;
      while (p < n && (std::isalnum(static_cast<unsigned char>(css[p])) ||
                       css[p] == '-' || css[p] == '_')) {
        ++p;
      }
      std::string atName = ToLower(css.substr(nameStart, p - nameStart));

      // Ищем ближайшую ';' или '{' вне кавычек.
      size_t preludeStart = p;
      char quote = 0;
      while (p < n) {
        char c = css[p];
        if (quote) {
          if (c == '\\' && p + 1 < n) ++p;
          else if (c == quote) quote = 0;
        } else if (c == '"' || c == '\'') {
          quote = c;
        } else if (c == ';' || c == '{') {
          break;
        }
        ++p;
      }
      std::string prelude = Trim(css.substr(preludeStart, p - preludeStart));
      if (p >= n) break;

      if (css[p] == ';') {
        pos = p + 1;
        if (atName == "import") {
          ImportRule imp;
          imp.set_url(prelude);
          sheet.import_rules.push_back(std::move(imp));
        } else if (atName == "layer") {
          // @layer base, components, utilities;
          for (const auto& lname : cssparser::SplitTopLevel(prelude, ',')) {
            std::string trimmedName = Trim(lname);
            std::string full =
                activeLayer.empty() ? trimmedName : (activeLayer + "." + trimmedName);
            RegisterLayer(sheet, full);
          }
        }
        continue;
      }

      // Блочное at-правило { ... }.
      size_t closeBrace = FindMatchingBrace(css, p);
      std::string_view inner = css.substr(p + 1, closeBrace - p - 1);
      pos = (closeBrace < n) ? closeBrace + 1 : n;

      if (atName == "media") {
        MediaRule mr;
        mr.set_condition(prelude);
        ParseBlock(inner, sheet, activeLayer, &mr.rules(), sourceOrder);
        sheet.media_rules.push_back(std::move(mr));
      } else if (atName == "supports") {
        auto cond = queries::SupportsCondition::parse(prelude);
        if (cond.evaluate()) {
          ParseBlock(inner, sheet, activeLayer, targetRules, sourceOrder);
        }
      } else if (atName == "layer") {
        LayerRule lr;
        std::string full =
            activeLayer.empty() ? prelude : (activeLayer + "." + prelude);
        for (const auto& seg : cssparser::SplitTopLevel(full, '.')) {
          lr.add_name_segment(Trim(seg));
        }
        std::string regName = lr.full_name();
        RegisterLayer(sheet, regName);
        ParseBlock(inner, sheet, regName, &lr.rules(), sourceOrder);
        // Добавляем правила слоя также в основной поток с пометкой layer_name.
        for (const auto& r : lr.rules()) {
          if (targetRules) targetRules->push_back(r);
        }
        sheet.layer_rules.push_back(std::move(lr));
      } else if (atName == "container") {
        ContainerRule cr;
        size_t lp = prelude.find('(');
        if (lp != std::string::npos) {
          cr.set_name(Trim(std::string_view(prelude).substr(0, lp)));
          cr.set_condition(Trim(std::string_view(prelude).substr(lp)));
        } else {
          cr.set_condition(prelude);
        }
        ParseBlock(inner, sheet, activeLayer, &cr.rules(), sourceOrder);
        sheet.container_rules.push_back(std::move(cr));
      } else if (atName == "keyframes" || atName == "-webkit-keyframes") {
        KeyframesRule kr;
        kr.set_name(prelude);
        size_t kp = 0;
        while (kp < inner.size()) {
          size_t kb = inner.find('{', kp);
          if (kb == std::string_view::npos) break;
          size_t ke = FindMatchingBrace(inner, kb);
          std::string keyStr = Trim(inner.substr(kp, kb - kp));
          auto block = properties::PropertyDeclarationBlock::parse(
              inner.substr(kb + 1, ke - kb - 1));
          for (const auto& stop : cssparser::SplitTopLevel(keyStr, ',')) {
            std::string st = ToLower(Trim(stop));
            float off = 0.0f;
            if (st == "from") off = 0.0f;
            else if (st == "to") off = 1.0f;
            else off = std::strtof(st.c_str(), nullptr) / 100.0f;
            kr.add_keyframe(off, block);
          }
          kp = (ke < inner.size()) ? ke + 1 : inner.size();
        }
        sheet.keyframes_rules.push_back(std::move(kr));
      } else if (atName == "font-face") {
        FontFaceRule ff;
        auto block = properties::PropertyDeclarationBlock::parse(inner);
        for (const auto& d : block.declarations()) {
          if (d.name == "font-family") {
            std::string fam = d.value;
            if (fam.size() >= 2 &&
                ((fam.front() == '"' && fam.back() == '"') ||
                 (fam.front() == '\'' && fam.back() == '\''))) {
              fam = fam.substr(1, fam.size() - 2);
            }
            ff.set_family(fam);
          } else if (d.name == "src") {
            ff.set_src(d.value);
          } else if (d.name == "font-weight") {
            float w = (ToLower(d.value) == "bold")
                          ? 700.0f
                          : std::strtof(d.value.c_str(), nullptr);
            if (w > 0.0f) ff.set_weight(w, w);
          } else if (d.name == "font-style") {
            std::string lv = ToLower(d.value);
            if (lv == "italic") ff.set_style(values::specified::FontStyle::Italic);
            else if (lv == "oblique") ff.set_style(values::specified::FontStyle::Oblique);
          }
        }
        sheet.font_face_rules.push_back(std::move(ff));
      }
      continue;
    }

    // Обычное правило стиля: selector { declarations / nested rules }.
    size_t brace = pos;
    char quote = 0;
    while (brace < n) {
      char c = css[brace];
      if (quote) {
        if (c == '\\' && brace + 1 < n) ++brace;
        else if (c == quote) quote = 0;
      } else if (c == '"' || c == '\'') {
        quote = c;
      } else if (c == '{') {
        break;
      }
      ++brace;
    }
    if (brace >= n) break;

    std::string selectorText = Trim(css.substr(pos, brace - pos));
    size_t closeBrace = FindMatchingBrace(css, brace);
    std::string_view body = css.substr(brace + 1, closeBrace - brace - 1);
    pos = (closeBrace < n) ? closeBrace + 1 : n;

    if (selectorText.empty()) continue;

    // Отделяем собственные декларации от вложенных правил (CSS Nesting).
    std::string ownDecls;
    std::vector<std::pair<std::string, std::string>> nestedRules;
    size_t bp = 0;
    while (bp < body.size()) {
      while (bp < body.size() &&
             (std::isspace(static_cast<unsigned char>(body[bp])) ||
              body[bp] == ';')) {
        ++bp;
      }
      if (bp >= body.size()) break;
      size_t start = bp;
      char q = 0;
      while (bp < body.size()) {
        char c = body[bp];
        if (q) {
          if (c == '\\' && bp + 1 < body.size()) ++bp;
          else if (c == q) q = 0;
        } else if (c == '"' || c == '\'') {
          q = c;
        } else if (c == ';' || c == '{') {
          break;
        }
        ++bp;
      }
      if (bp < body.size() && body[bp] == '{') {
        std::string nestedSel = Trim(body.substr(start, bp - start));
        size_t nbEnd = FindMatchingBrace(body, bp);
        std::string nestedBody(body.substr(bp + 1, nbEnd - bp - 1));
        nestedRules.emplace_back(std::move(nestedSel), std::move(nestedBody));
        bp = (nbEnd < body.size()) ? nbEnd + 1 : body.size();
      } else {
        ownDecls.append(body.substr(start, bp - start));
        ownDecls.push_back(';');
        if (bp < body.size()) ++bp;
      }
    }

    StyleRule rule;
    rule.set_selector_text(selectorText);
    rule.declarations() = properties::PropertyDeclarationBlock::parse(ownDecls);
    rule.layer_name = activeLayer;
    rule.source_order = ++sourceOrder;
    if (targetRules && !rule.declarations().empty()) {
      targetRules->push_back(std::move(rule));
    }

    // Рекурсивное разворачивание вложенных правил CSS Nesting.
    for (const auto& [nsel, nbody] : nestedRules) {
      std::string combined = CombineNestedSelector(selectorText, nsel);
      std::string synthetic = combined + " { " + nbody + " }";
      ParseBlock(synthetic, sheet, activeLayer, targetRules, sourceOrder);
    }
  }
}

}  // namespace style::stylesheets
