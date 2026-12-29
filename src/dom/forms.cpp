/* MPL 2.0 - dom/forms
 *
 * Реализация HTML5 Forms, FormData и Constraint Validation API.
 */
#include "dom/forms.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <regex>
#include <sstream>

namespace dom::forms {

namespace {

std::string ToLowerAscii(std::string_view s) {
  std::string out;
  out.reserve(s.size());
  for (unsigned char c : s) out.push_back(static_cast<char>(std::tolower(c)));
  return out;
}

std::string ToUpperAscii(std::string_view s) {
  std::string out;
  out.reserve(s.size());
  for (unsigned char c : s) out.push_back(static_cast<char>(std::toupper(c)));
  return out;
}

std::string PercentEncodeForm(std::string_view s) {
  static constexpr char kHex[] = "0123456789ABCDEF";
  std::string out;
  out.reserve(s.size() + 8);
  for (unsigned char c : s) {
    if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '*') {
      out.push_back(static_cast<char>(c));
    } else if (c == ' ') {
      out.push_back('+');
    } else {
      out.push_back('%');
      out.push_back(kHex[(c >> 4) & 0xF]);
      out.push_back(kHex[c & 0xF]);
    }
  }
  return out;
}

bool IsValidEmail(std::string_view v) {
  auto at = v.find('@');
  if (at == std::string_view::npos || at == 0 || at + 1 >= v.size()) return false;
  if (v.find('@', at + 1) != std::string_view::npos) return false;
  for (unsigned char c : v) {
    if (std::isspace(c)) return false;
  }
  std::string_view domain = v.substr(at + 1);
  if (domain.front() == '.' || domain.back() == '.') return false;
  return true;
}

bool IsValidUrl(std::string_view v) {
  auto sep = v.find("://");
  if (sep == std::string_view::npos || sep == 0) return false;
  for (size_t i = 0; i < sep; ++i) {
    unsigned char c = static_cast<unsigned char>(v[i]);
    if (!std::isalnum(c) && c != '+' && c != '-' && c != '.') return false;
  }
  return sep + 3 < v.size() && v.find(' ') == std::string_view::npos;
}

void CollectFormControls(const dom::Node& root,
                         std::vector<const dom::Element*>& out) {
  for (const auto& ch : root.childNodes()) {
    if (ch->nodeType() != dom::NodeType::Element) continue;
    const auto* el = static_cast<const dom::Element*>(ch.get());
    const std::string& tag = el->localName();
    if (tag == "input" || tag == "textarea" || tag == "select" || tag == "button") {
      out.push_back(el);
    }
    CollectFormControls(*el, out);
  }
}

bool IsControlDisabled(const dom::Element& el) {
  if (el.hasAttribute("disabled")) return true;
  const dom::Element* p = el.parentElement();
  while (p) {
    if (p->localName() == "fieldset" && p->hasAttribute("disabled")) return true;
    p = p->parentElement();
  }
  return false;
}

}  // namespace

std::string GetControlValue(const dom::Element& control) {
  const std::string& tag = control.localName();
  if (tag == "input") {
    if (!control.inputValue.empty()) return control.inputValue;
    if (control.hasAttribute("value")) return control.getAttribute("value");
    std::string type = ToLowerAscii(control.getAttribute("type"));
    if (type == "checkbox" || type == "radio") return "on";
    return "";
  }
  if (tag == "textarea") {
    return !control.inputValue.empty() ? control.inputValue : control.textContent();
  }
  if (tag == "select") {
    if (!control.inputValue.empty()) return control.inputValue;
    std::string firstVal;
    bool hasFirst = false;
    auto scan = [&](auto& self, const dom::Node& n) -> std::optional<std::string> {
      for (const auto& ch : n.childNodes()) {
        if (ch->nodeType() != dom::NodeType::Element) continue;
        const auto& opt = static_cast<const dom::Element&>(*ch);
        if (opt.localName() == "option") {
          std::string v = opt.hasAttribute("value") ? opt.getAttribute("value")
                                                    : opt.textContent();
          if (!hasFirst) {
            firstVal = v;
            hasFirst = true;
          }
          if (opt.checked || opt.hasAttribute("selected")) return v;
        }
        if (auto res = self(self, opt)) return res;
      }
      return std::nullopt;
    };
    if (auto sel = scan(scan, control)) return *sel;
    return firstVal;
  }
  return control.getAttribute("value");
}

ValidityState CheckControlValidity(const dom::Element& control) {
  ValidityState st;
  if (IsControlDisabled(control)) return st;

  const std::string& tag = control.localName();
  if (tag != "input" && tag != "textarea" && tag != "select") return st;

  std::string type = (tag == "input") ? ToLowerAscii(control.getAttribute("type")) : tag;
  if (type.empty()) type = "text";
  if (type == "hidden" || type == "button" || type == "submit" || type == "reset") {
    return st;
  }

  std::string val = GetControlValue(control);
  bool required = control.hasAttribute("required");

  // 1. valueMissing
  if (required) {
    if (type == "checkbox" || type == "radio") {
      bool isChecked = control.checked || control.hasAttribute("checked");
      if (!isChecked) {
        st.valueMissing = true;
        st.validationMessage = "Please check this box if you want to proceed.";
        return st;
      }
    } else if (val.empty()) {
      st.valueMissing = true;
      st.validationMessage = "Please fill out this field.";
      return st;
    }
  }

  if (val.empty()) return st;

  // 2. typeMismatch (email / url)
  if (type == "email" && !IsValidEmail(val)) {
    st.typeMismatch = true;
    st.validationMessage = "Please enter an email address.";
  } else if (type == "url" && !IsValidUrl(val)) {
    st.typeMismatch = true;
    st.validationMessage = "Please enter a URL.";
  }

  // 3. minlength / maxlength
  if (control.hasAttribute("minlength")) {
    int minL = std::atoi(control.getAttribute("minlength").c_str());
    if (minL > 0 && static_cast<int>(val.size()) < minL) {
      st.tooShort = true;
      st.validationMessage = "Value is shorter than minlength.";
    }
  }
  if (control.hasAttribute("maxlength")) {
    int maxL = std::atoi(control.getAttribute("maxlength").c_str());
    if (maxL >= 0 && static_cast<int>(val.size()) > maxL) {
      st.tooLong = true;
      st.validationMessage = "Value exceeds maxlength.";
    }
  }

  // 4. pattern (HTML5: полное совпадение строки с регулярным выражением)
  if (control.hasAttribute("pattern")) {
    std::string pat = control.getAttribute("pattern");
    try {
      std::regex re(pat, std::regex::ECMAScript);
      if (!std::regex_match(val, re)) {
        st.patternMismatch = true;
        st.validationMessage = "Please match the requested format.";
      }
    } catch (const std::regex_error&) {
      // Некорректный regex в атрибуте pattern игнорируется по спецификации HTML5
    }
  }

  // 5. Числовые ограничения (min / max / step) для type="number" и type="range"
  if (type == "number" || type == "range") {
    char* endPtr = nullptr;
    double num = std::strtod(val.c_str(), &endPtr);
    if (!endPtr || *endPtr != '\0' || std::isnan(num)) {
      st.typeMismatch = true;
      st.validationMessage = "Please enter a number.";
    } else {
      double minV = 0.0;
      bool hasMin = false;
      if (control.hasAttribute("min")) {
        minV = std::strtod(control.getAttribute("min").c_str(), nullptr);
        hasMin = true;
        if (num < minV) {
          st.rangeUnderflow = true;
          st.validationMessage = "Value is below minimum.";
        }
      }
      if (control.hasAttribute("max")) {
        double maxV = std::strtod(control.getAttribute("max").c_str(), nullptr);
        if (num > maxV) {
          st.rangeOverflow = true;
          st.validationMessage = "Value exceeds maximum.";
        }
      }
      if (control.hasAttribute("step")) {
        std::string stepStr = ToLowerAscii(control.getAttribute("step"));
        if (stepStr != "any") {
          double step = std::strtod(stepStr.c_str(), nullptr);
          if (step > 0.0) {
            double base = hasMin ? minV : 0.0;
            double rem = std::fmod(std::abs(num - base), step);
            if (rem > 1e-6 && std::abs(rem - step) > 1e-6) {
              st.stepMismatch = true;
              st.validationMessage = "Please select a valid step value.";
            }
          }
        }
      }
    }
  }

  return st;
}

bool CheckFormValidity(dom::Element& formEl,
                       std::vector<dom::Element*>* invalidControls) {
  if (formEl.hasAttribute("novalidate")) return true;
  std::vector<const dom::Element*> controls;
  CollectFormControls(formEl, controls);
  bool allValid = true;
  for (const dom::Element* c : controls) {
    auto st = CheckControlValidity(*c);
    if (!st.valid()) {
      allValid = false;
      if (invalidControls) {
        invalidControls->push_back(const_cast<dom::Element*>(c));
      }
    }
  }
  return allValid;
}

void SelectRadioInGroup(dom::Element& radioEl) {
  std::string name = radioEl.getAttribute("name");
  dom::Element* scope = radioEl.closest("form");
  dom::Node* root = scope ? static_cast<dom::Node*>(scope)
                          : static_cast<dom::Node*>(radioEl.ownerDocument());
  if (!root) {
    radioEl.checked = true;
    return;
  }
  std::vector<const dom::Element*> controls;
  CollectFormControls(*root, controls);
  for (const dom::Element* c : controls) {
    if (c->localName() == "input" &&
        ToLowerAscii(c->getAttribute("type")) == "radio" &&
        !name.empty() && c->getAttribute("name") == name) {
      auto* mut = const_cast<dom::Element*>(c);
      mut->checked = (mut == &radioEl);
      if (mut->checked) mut->setAttribute("checked", "");
      else mut->removeAttribute("checked");
    }
  }
}

void ResetForm(dom::Element& formEl) {
  std::vector<const dom::Element*> controls;
  CollectFormControls(formEl, controls);
  for (const dom::Element* c : controls) {
    auto* mut = const_cast<dom::Element*>(c);
    if (mut->localName() == "input") {
      mut->inputValue = mut->getAttribute("value");
      mut->checked = mut->hasAttribute("checked");
    } else if (mut->localName() == "textarea") {
      mut->inputValue = mut->textContent();
    } else if (mut->localName() == "select") {
      mut->inputValue.clear();
    }
  }
}

std::vector<FormFieldEntry> ConstructFormData(const dom::Element& formEl,
                                              const dom::Element* submitter) {
  std::vector<FormFieldEntry> out;
  std::vector<const dom::Element*> controls;
  CollectFormControls(formEl, controls);

  for (const dom::Element* c : controls) {
    if (IsControlDisabled(*c)) continue;
    std::string name = c->getAttribute("name");
    if (name.empty()) continue;

    const std::string& tag = c->localName();
    if (tag == "button") {
      if (c != submitter) continue;
      out.push_back({name, c->getAttribute("value"), false, "", ""});
      continue;
    }
    if (tag == "input") {
      std::string type = ToLowerAscii(c->getAttribute("type"));
      if (type == "submit" || type == "button" || type == "reset") {
        if (c != submitter) continue;
      }
      if (type == "checkbox" || type == "radio") {
        if (!(c->checked || c->hasAttribute("checked"))) continue;
      }
      out.push_back({name, GetControlValue(*c), false, "", ""});
      continue;
    }
    if (tag == "textarea" || tag == "select") {
      out.push_back({name, GetControlValue(*c), false, "", ""});
    }
  }
  return out;
}

std::string EncodeUrlEncoded(const std::vector<FormFieldEntry>& entries) {
  std::string out;
  for (size_t i = 0; i < entries.size(); ++i) {
    if (i > 0) out.push_back('&');
    out += PercentEncodeForm(entries[i].name);
    out.push_back('=');
    out += PercentEncodeForm(entries[i].value);
  }
  return out;
}

std::string EncodeMultipartFormData(const std::vector<FormFieldEntry>& entries,
                                    std::string_view boundary) {
  std::ostringstream oss;
  for (const auto& e : entries) {
    oss << "--" << boundary << "\r\n";
    oss << "Content-Disposition: form-data; name=\"" << e.name << "\"";
    if (e.isFile) {
      oss << "; filename=\"" << e.filename << "\"\r\n";
      oss << "Content-Type: "
          << (e.contentType.empty() ? "application/octet-stream" : e.contentType)
          << "\r\n\r\n";
    } else {
      oss << "\r\n\r\n";
    }
    oss << e.value << "\r\n";
  }
  oss << "--" << boundary << "--\r\n";
  return oss.str();
}

EncodedFormSubmission BuildFormSubmission(const dom::Element& formEl,
                                          std::string_view documentUrl,
                                          const dom::Element* submitter) {
  EncodedFormSubmission sub;
  std::string method = ToUpperAscii(formEl.getAttribute("method"));
  sub.method = (method == "POST") ? "POST" : "GET";

  std::string action = formEl.getAttribute("action");
  if (action.empty()) {
    sub.actionUrl = std::string(documentUrl);
  } else if (action.find("://") != std::string::npos) {
    sub.actionUrl = action;
  } else if (action[0] == '/') {
    auto sep = documentUrl.find("://");
    if (sep != std::string_view::npos) {
      auto slash = documentUrl.find('/', sep + 3);
      std::string_view origin = (slash == std::string_view::npos)
                                    ? documentUrl
                                    : documentUrl.substr(0, slash);
      sub.actionUrl = std::string(origin) + action;
    } else {
      sub.actionUrl = action;
    }
  } else {
    sub.actionUrl = action;
  }

  auto entries = ConstructFormData(formEl, submitter);
  std::string enctype = ToLowerAscii(formEl.getAttribute("enctype"));

  if (sub.method == "GET") {
    std::string qs = EncodeUrlEncoded(entries);
    if (!qs.empty()) {
      auto qPos = sub.actionUrl.find('?');
      if (qPos != std::string::npos) sub.actionUrl.resize(qPos);
      sub.actionUrl += "?" + qs;
    }
    sub.contentType = "application/x-www-form-urlencoded";
  } else if (enctype == "multipart/form-data") {
    const std::string boundary = "----FirefoxCppFormBoundary7MA4YWxkTrZu0gW";
    sub.contentType = "multipart/form-data; boundary=" + boundary;
    sub.body = EncodeMultipartFormData(entries, boundary);
  } else {
    sub.contentType = "application/x-www-form-urlencoded";
    sub.body = EncodeUrlEncoded(entries);
  }
  return sub;
}

}  // namespace dom::forms
