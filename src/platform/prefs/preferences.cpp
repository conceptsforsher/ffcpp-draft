/* MPL 2.0 - platform/prefs
 *
 * Реализация Preferences (аналог modules/libpref/Preferences.cpp).
 */

#include "platform/prefs/preferences.hpp"

#include "platform/io/path_utils.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cstdint>
#include <limits>

namespace platform {

// --- PrefValue ---

PrefValue PrefValue::MakeBool(bool aValue) {
  PrefValue v;
  v.type = PrefType::Bool;
  v.bool_value = aValue;
  return v;
}

PrefValue PrefValue::MakeInt(int32_t aValue) {
  PrefValue v;
  v.type = PrefType::Int;
  v.int_value = aValue;
  return v;
}

PrefValue PrefValue::MakeString(std::string aValue) {
  PrefValue v;
  v.type = PrefType::String;
  v.string_value = std::move(aValue);
  return v;
}

bool PrefValue::AsBool(bool& aOut) const noexcept {
  if (type != PrefType::Bool) {
    return false;
  }
  aOut = bool_value;
  return true;
}

bool PrefValue::AsInt(int32_t& aOut) const noexcept {
  if (type != PrefType::Int) {
    return false;
  }
  aOut = int_value;
  return true;
}

bool PrefValue::AsString(std::string& aOut) const {
  if (type != PrefType::String) {
    return false;
  }
  aOut = string_value;
  return true;
}

bool PrefValue::operator==(const PrefValue& aOther) const noexcept {
  if (type != aOther.type) {
    return false;
  }
  switch (type) {
    case PrefType::Invalid:
      return true;
    case PrefType::Bool:
      return bool_value == aOther.bool_value;
    case PrefType::Int:
      return int_value == aOther.int_value;
    case PrefType::String:
      return string_value == aOther.string_value;
  }
  return false;
}

// --- Стандартные настройки Firefox по умолчанию ---

std::vector<std::pair<std::string, PrefValue>> GetStandardDefaultPrefs() {
  return {
      {"browser.startup.homepage", PrefValue::MakeString("about:home")},
      {"browser.startup.page", PrefValue::MakeInt(1)},
      {"browser.tabs.loadInBackground", PrefValue::MakeBool(true)},
      {"browser.tabs.warnOnClose", PrefValue::MakeBool(true)},
      {"browser.cache.disk.enable", PrefValue::MakeBool(true)},
      {"browser.sessionstore.interval", PrefValue::MakeInt(15000)},
      {"dom.max_script_run_time", PrefValue::MakeInt(10)},
      {"general.useragent.locale", PrefValue::MakeString("en-US")},
      {"gfx.webrender.all", PrefValue::MakeBool(false)},
      {"javascript.enabled", PrefValue::MakeBool(true)},
      {"layout.css.devPixelsPerPx", PrefValue::MakeString("-1.0")},
      {"layout.css.dpi", PrefValue::MakeInt(-1)},
      {"network.cookie.cookieBehavior", PrefValue::MakeInt(0)},
      {"network.cookie.lifetimePolicy", PrefValue::MakeInt(0)},
      {"network.dns.disablePrefetch", PrefValue::MakeBool(false)},
      {"network.http.max-connections", PrefValue::MakeInt(900)},
      {"network.http.max-connections-per-server", PrefValue::MakeInt(15)},
      {"network.http.max-persistent-connections-per-server", PrefValue::MakeInt(6)},
      {"network.http.pipelining", PrefValue::MakeBool(true)},
      {"privacy.trackingprotection.enabled", PrefValue::MakeBool(false)},
      {"privacy.trackingprotection.pbmode.enabled", PrefValue::MakeBool(true)},
      {"security.tls.version.max", PrefValue::MakeInt(4)},
      {"security.tls.version.min", PrefValue::MakeInt(3)},
  };
}

// --- Preferences ---

Preferences::Preferences() { LoadStandardDefaults(); }

void Preferences::LoadStandardDefaults() {
  std::lock_guard<std::mutex> lock(mutex_);
  for (const auto& [name, value] : GetStandardDefaultPrefs()) {
    SetDefaultIfAbsentLocked(name, value);
  }
}

void Preferences::SetDefaultFromParser(std::string_view aName, const PrefValue& aValue) {
  if (aName.empty() || !aValue.IsValid()) {
    return;
  }
  std::lock_guard<std::mutex> lock(mutex_);
  std::string key(aName);
  auto it = entries_.find(key);
  if (it == entries_.end()) {
    PrefEntry entry;
    entry.default_value = aValue;
    entries_.emplace(std::move(key), std::move(entry));
  } else if (!it->second.locked) {
    it->second.default_value = aValue;
  }
}

void Preferences::SetUserFromParser(std::string_view aName, const PrefValue& aValue) {
  if (aName.empty() || !aValue.IsValid()) {
    return;
  }
  std::lock_guard<std::mutex> lock(mutex_);
  std::string key(aName);
  auto it = entries_.find(key);
  if (it == entries_.end()) {
    PrefEntry entry;
    entry.user_value = aValue;
    entries_.emplace(std::move(key), std::move(entry));
  } else if (!it->second.locked) {
    it->second.user_value = aValue;
  }
}

bool Preferences::HasDefaultFromParser(std::string_view aName) const {
  std::lock_guard<std::mutex> lock(mutex_);
  auto it = entries_.find(std::string(aName));
  return it != entries_.end() && it->second.default_value.IsValid();
}

PrefValue Preferences::GetEffectiveValueLocked(const PrefEntry& aEntry) const noexcept {
  if (aEntry.locked) {
    return aEntry.default_value;
  }
  if (aEntry.user_value.IsValid()) {
    return aEntry.user_value;
  }
  return aEntry.default_value;
}

bool Preferences::GetBool(std::string_view aName, bool aDefault) const {
  bool out = aDefault;
  (void)TryGetBool(aName, out);
  return out;
}

int32_t Preferences::GetInt(std::string_view aName, int32_t aDefault) const {
  int32_t out = aDefault;
  (void)TryGetInt(aName, out);
  return out;
}

std::string Preferences::GetString(std::string_view aName, std::string_view aDefault) const {
  std::lock_guard<std::mutex> lock(mutex_);
  auto it = entries_.find(std::string(aName));
  if (it == entries_.end()) {
    return std::string(aDefault);
  }
  PrefValue eff = GetEffectiveValueLocked(it->second);
  if (eff.type == PrefType::String) {
    return eff.string_value;
  }
  return std::string(aDefault);
}

bool Preferences::TryGetBool(std::string_view aName, bool& aOut) const {
  std::lock_guard<std::mutex> lock(mutex_);
  auto it = entries_.find(std::string(aName));
  if (it == entries_.end()) {
    return false;
  }
  return GetEffectiveValueLocked(it->second).AsBool(aOut);
}

bool Preferences::TryGetInt(std::string_view aName, int32_t& aOut) const {
  std::lock_guard<std::mutex> lock(mutex_);
  auto it = entries_.find(std::string(aName));
  if (it == entries_.end()) {
    return false;
  }
  return GetEffectiveValueLocked(it->second).AsInt(aOut);
}

bool Preferences::TryGetString(std::string_view aName, std::string& aOut) const {
  std::lock_guard<std::mutex> lock(mutex_);
  auto it = entries_.find(std::string(aName));
  if (it == entries_.end()) {
    return false;
  }
  return GetEffectiveValueLocked(it->second).AsString(aOut);
}

PrefType Preferences::GetPrefType(std::string_view aName) const {
  std::lock_guard<std::mutex> lock(mutex_);
  auto it = entries_.find(std::string(aName));
  if (it == entries_.end()) {
    return PrefType::Invalid;
  }
  return GetEffectiveValueLocked(it->second).type;
}

PrefType Preferences::GetDefaultType(std::string_view aName) const {
  std::lock_guard<std::mutex> lock(mutex_);
  auto it = entries_.find(std::string(aName));
  if (it == entries_.end()) {
    return PrefType::Invalid;
  }
  return it->second.default_value.type;
}

PrefType Preferences::GetUserType(std::string_view aName) const {
  std::lock_guard<std::mutex> lock(mutex_);
  auto it = entries_.find(std::string(aName));
  if (it == entries_.end()) {
    return PrefType::Invalid;
  }
  return it->second.user_value.type;
}

bool Preferences::HasUserValue(std::string_view aName) const {
  std::lock_guard<std::mutex> lock(mutex_);
  auto it = entries_.find(std::string(aName));
  return it != entries_.end() && it->second.user_value.IsValid();
}

bool Preferences::HasDefaultValue(std::string_view aName) const {
  std::lock_guard<std::mutex> lock(mutex_);
  auto it = entries_.find(std::string(aName));
  return it != entries_.end() && it->second.default_value.IsValid();
}

bool Preferences::HasPref(std::string_view aName) const {
  return GetPrefType(aName) != PrefType::Invalid;
}

bool Preferences::SetValueLocked(std::string_view aName, const PrefValue& aValue,
                                 bool aIsUser, std::vector<std::string>& aChanged) {
  if (aName.empty() || !aValue.IsValid()) {
    return false;
  }
  std::string key(aName);
  auto it = entries_.find(key);
  if (it != entries_.end() && it->second.locked) {
    return false;
  }

  PrefEntry& entry = (it == entries_.end()) ? entries_[key] : it->second;
  const PrefValue before = GetEffectiveValueLocked(entry);

  if (aIsUser) {
    entry.user_value = aValue;
  } else {
    entry.default_value = aValue;
  }

  const PrefValue after = GetEffectiveValueLocked(entry);
  if (before != after) {
    aChanged.push_back(std::move(key));
  }
  return true;
}

bool Preferences::SetBool(std::string_view aName, bool aValue) {
  std::vector<std::string> changed;
  bool ok = false;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    ok = SetValueLocked(aName, PrefValue::MakeBool(aValue), /*aIsUser=*/true, changed);
  }
  NotifyObservers(changed);
  return ok;
}

bool Preferences::SetInt(std::string_view aName, int32_t aValue) {
  std::vector<std::string> changed;
  bool ok = false;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    ok = SetValueLocked(aName, PrefValue::MakeInt(aValue), /*aIsUser=*/true, changed);
  }
  NotifyObservers(changed);
  return ok;
}

bool Preferences::SetString(std::string_view aName, std::string_view aValue) {
  std::vector<std::string> changed;
  bool ok = false;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    ok = SetValueLocked(aName, PrefValue::MakeString(std::string(aValue)), /*aIsUser=*/true,
                        changed);
  }
  NotifyObservers(changed);
  return ok;
}

bool Preferences::SetDefaultBool(std::string_view aName, bool aValue) {
  std::vector<std::string> changed;
  bool ok = false;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    ok = SetValueLocked(aName, PrefValue::MakeBool(aValue), /*aIsUser=*/false, changed);
  }
  NotifyObservers(changed);
  return ok;
}

bool Preferences::SetDefaultInt(std::string_view aName, int32_t aValue) {
  std::vector<std::string> changed;
  bool ok = false;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    ok = SetValueLocked(aName, PrefValue::MakeInt(aValue), /*aIsUser=*/false, changed);
  }
  NotifyObservers(changed);
  return ok;
}

bool Preferences::SetDefaultString(std::string_view aName, std::string_view aValue) {
  std::vector<std::string> changed;
  bool ok = false;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    ok = SetValueLocked(aName, PrefValue::MakeString(std::string(aValue)), /*aIsUser=*/false,
                        changed);
  }
  NotifyObservers(changed);
  return ok;
}

void Preferences::SetDefaultIfAbsentLocked(std::string_view aName, PrefValue aValue) {
  std::string key(aName);
  auto it = entries_.find(key);
  if (it == entries_.end()) {
    PrefEntry entry;
    entry.default_value = std::move(aValue);
    entries_.emplace(std::move(key), std::move(entry));
  } else if (!it->second.default_value.IsValid()) {
    it->second.default_value = std::move(aValue);
  }
}

bool Preferences::ClearUserPrefLocked(std::string_view aName, std::vector<std::string>& aChanged) {
  auto it = entries_.find(std::string(aName));
  if (it == entries_.end()) {
    return true;
  }
  if (it->second.locked) {
    return false;
  }
  const PrefValue before = GetEffectiveValueLocked(it->second);
  it->second.user_value = PrefValue{};
  const PrefValue after = GetEffectiveValueLocked(it->second);
  if (before != after) {
    aChanged.emplace_back(aName);
  }
  return true;
}

bool Preferences::LockPrefLocked(std::string_view aName, std::vector<std::string>& aChanged) {
  if (aName.empty()) {
    return false;
  }
  std::string key(aName);
  auto it = entries_.find(key);
  if (it == entries_.end()) {
    PrefEntry entry;
    entry.locked = true;
    entries_.emplace(key, entry);
    return true;
  }
  if (it->second.locked) {
    return true;
  }
  const PrefValue before = GetEffectiveValueLocked(it->second);
  it->second.locked = true;
  const PrefValue after = GetEffectiveValueLocked(it->second);
  if (before != after) {
    aChanged.push_back(std::move(key));
  }
  return true;
}

bool Preferences::UnlockPrefLocked(std::string_view aName, std::vector<std::string>& aChanged) {
  auto it = entries_.find(std::string(aName));
  if (it == entries_.end()) {
    return true;
  }
  if (!it->second.locked) {
    return true;
  }
  const PrefValue before = GetEffectiveValueLocked(it->second);
  it->second.locked = false;
  const PrefValue after = GetEffectiveValueLocked(it->second);
  if (before != after) {
    aChanged.emplace_back(aName);
  }
  return true;
}

bool Preferences::ClearUserPref(std::string_view aName) {
  std::vector<std::string> changed;
  bool ok = false;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    ok = ClearUserPrefLocked(aName, changed);
  }
  NotifyObservers(changed);
  return ok;
}

bool Preferences::LockPref(std::string_view aName) {
  std::vector<std::string> changed;
  bool ok = false;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    ok = LockPrefLocked(aName, changed);
  }
  NotifyObservers(changed);
  return ok;
}

bool Preferences::UnlockPref(std::string_view aName) {
  std::vector<std::string> changed;
  bool ok = false;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    ok = UnlockPrefLocked(aName, changed);
  }
  NotifyObservers(changed);
  return ok;
}

bool Preferences::IsLocked(std::string_view aName) const {
  std::lock_guard<std::mutex> lock(mutex_);
  auto it = entries_.find(std::string(aName));
  return it != entries_.end() && it->second.locked;
}

std::vector<std::string> Preferences::GetChildList(std::string_view aPrefix) const {
  std::lock_guard<std::mutex> lock(mutex_);
  std::vector<std::string> result;
  for (const auto& [name, entry] : entries_) {
    if (!entry.default_value.IsValid() && !entry.user_value.IsValid()) {
      continue;
    }
    if (aPrefix.empty() || name.starts_with(aPrefix)) {
      result.push_back(name);
    }
  }
  std::sort(result.begin(), result.end());
  return result;
}

std::vector<std::string> Preferences::GetAllPrefNames() const { return GetChildList(""); }

bool Preferences::PrefixMatches(std::string_view aPrefix, std::string_view aPrefName) noexcept {
  if (aPrefix.empty()) {
    return true;
  }
  if (aPrefName == aPrefix) {
    return true;
  }
  if (aPrefix.back() == '.') {
    return aPrefName.starts_with(aPrefix);
  }
  return aPrefName.size() > aPrefix.size() &&
         aPrefName.starts_with(aPrefix) &&
         aPrefName[aPrefix.size()] == '.';
}

Preferences::ObserverId Preferences::AddObserver(std::string_view aPrefix,
                                                 PrefObserver aObserver) {
  std::lock_guard<std::mutex> lock(mutex_);
  const ObserverId id = next_observer_id_++;
  observers_.push_back(ObserverEntry{id, std::string(aPrefix), std::move(aObserver)});
  return id;
}

size_t Preferences::RemoveObserver(std::string_view aPrefix) {
  std::lock_guard<std::mutex> lock(mutex_);
  const size_t before = observers_.size();
  observers_.erase(
      std::remove_if(observers_.begin(), observers_.end(),
                     [aPrefix](const ObserverEntry& e) { return e.prefix == aPrefix; }),
      observers_.end());
  return before - observers_.size();
}

bool Preferences::RemoveObserverById(ObserverId aId) {
  std::lock_guard<std::mutex> lock(mutex_);
  auto it = std::find_if(observers_.begin(), observers_.end(),
                         [aId](const ObserverEntry& e) { return e.id == aId; });
  if (it == observers_.end()) {
    return false;
  }
  observers_.erase(it);
  return true;
}

void Preferences::NotifyObservers(const std::vector<std::string>& aChangedNames) const {
  if (aChangedNames.empty()) {
    return;
  }
  // Копируем затронутых наблюдателей под блокировкой, вызываем вне её,
  // чтобы исключить взаимные блокировки и реентрантные вызовы Preferences.
  std::vector<std::pair<PrefObserver, std::string>> pending;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    for (const std::string& name : aChangedNames) {
      for (const ObserverEntry& obs : observers_) {
        if (PrefixMatches(obs.prefix, name)) {
          pending.emplace_back(obs.callback, name);
        }
      }
    }
  }
  for (const auto& [cb, name] : pending) {
    if (cb) {
      cb(name);
    }
  }
}

void Preferences::ClearAll() {
  std::lock_guard<std::mutex> lock(mutex_);
  entries_.clear();
}

// --- Разбор prefs.js ---

namespace {

// Декодирует одну UTF-16 кодовую единицу \uXXXX в UTF-8 (с обработкой суррогатных пар).
void AppendUtf8CodePoint(std::string& out, uint32_t cp) {
  if (cp <= 0x7Fu) {
    out.push_back(static_cast<char>(cp));
  } else if (cp <= 0x7FFu) {
    out.push_back(static_cast<char>(0xC0u | (cp >> 6)));
    out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
  } else if (cp <= 0xFFFFu) {
    out.push_back(static_cast<char>(0xE0u | (cp >> 12)));
    out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
    out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
  } else {
    out.push_back(static_cast<char>(0xF0u | (cp >> 18)));
    out.push_back(static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu)));
    out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
    out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
  }
}

int HexDigitValue(char c) noexcept {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

}  // namespace

// Парсер prefs.js в пространстве имён platform (дружественный к Preferences).
class PrefsJsParser {
 public:
  PrefsJsParser(std::string_view aInput, Preferences& aPrefs)
      : input_(aInput), prefs_(aPrefs) {}

  bool Parse() {
    while (true) {
      SkipWhitespaceAndComments();
      if (Eof()) {
        return true;
      }
      if (!ParseStatement()) {
        return false;
      }
    }
  }

 private:
  bool Eof() const noexcept { return pos_ >= input_.size(); }

  char Peek(size_t aOffset = 0) const noexcept {
    return (pos_ + aOffset < input_.size()) ? input_[pos_ + aOffset] : '\0';
  }

  char Advance() noexcept {
    return (pos_ < input_.size()) ? input_[pos_++] : '\0';
  }

  void SkipWhitespaceAndComments() {
    while (!Eof()) {
      const char c = Peek();
      if (c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f' || c == '\v') {
        ++pos_;
      } else if (c == '/' && Peek(1) == '/') {
        pos_ += 2;
        while (!Eof() && Peek() != '\n') {
          ++pos_;
        }
      } else if (c == '/' && Peek(1) == '*') {
        pos_ += 2;
        while (!Eof()) {
          if (Peek() == '*' && Peek(1) == '/') {
            pos_ += 2;
            break;
          }
          ++pos_;
        }
      } else if (c == '#' && (pos_ == 0 || input_[pos_ - 1] == '\n')) {
        // Поддержка комментариев оболочки, встречающихся в профильных файлах.
        while (!Eof() && Peek() != '\n') {
          ++pos_;
        }
      } else {
        break;
      }
    }
  }

  bool ParseStatement() {
    const size_t name_start = pos_;
    while (!Eof() && (std::isalnum(static_cast<unsigned char>(Peek())) || Peek() == '_')) {
      ++pos_;
    }
    if (pos_ == name_start) {
      return false;
    }
    const std::string_view func_name = input_.substr(name_start, pos_ - name_start);

    SkipWhitespaceAndComments();
    if (Advance() != '(') {
      return false;
    }

    std::string pref_name;
    if (!ParseString(pref_name)) {
      return false;
    }

    SkipWhitespaceAndComments();

    // Одноаргументные директивы (unlockPref, clearUserPref).
    if (func_name == "unlockPref") {
      if (Peek() != ')') {
        return false;
      }
      Advance();
      if (Peek() == ';') {
        Advance();
      }
      prefs_.UnlockPref(pref_name);
      return true;
    }
    if (func_name == "clearUserPref") {
      if (Peek() != ')') {
        return false;
      }
      Advance();
      if (Peek() == ';') {
        Advance();
      }
      prefs_.ClearUserPref(pref_name);
      return true;
    }

    if (Advance() != ',') {
      return false;
    }

    SkipWhitespaceAndComments();
    PrefValue value;
    if (!ParseValue(value)) {
      return false;
    }

    SkipWhitespaceAndComments();
    if (Advance() != ')') {
      return false;
    }
    if (Peek() == ';') {
      Advance();
    }

    if (func_name == "pref" || func_name == "sticky_pref" || func_name == "defaultPref") {
      // В Mozilla preferences файлах pref() устанавливает значение по умолчанию,
      // затирая предыдущее, если настройка не заблокирована.
      prefs_.SetDefaultFromParser(pref_name, value);
      return true;
    }
    if (func_name == "user_pref") {
      prefs_.SetUserFromParser(pref_name, value);
      return true;
    }
    if (func_name == "lockPref") {
      prefs_.SetDefaultFromParser(pref_name, value);
      prefs_.LockPref(pref_name);
      return true;
    }
    // Неизвестные директивы игнорируем как Gecko при мягком разборе.
    return true;
  }

  bool ParseString(std::string& aOut) {
    const char quote = Advance();
    if (quote != '"' && quote != '\'') {
      return false;
    }
    aOut.clear();
    while (!Eof()) {
      const char c = Advance();
      if (c == quote) {
        return true;
      }
      if (c == '\n' || c == '\r') {
        return false;
      }
      if (c != '\\') {
        aOut.push_back(c);
        continue;
      }
      if (Eof()) {
        return false;
      }
      const char esc = Advance();
      switch (esc) {
        case '"':
          aOut.push_back('"');
          break;
        case '\'':
          aOut.push_back('\'');
          break;
        case '\\':
          aOut.push_back('\\');
          break;
        case 'n':
          aOut.push_back('\n');
          break;
        case 'r':
          aOut.push_back('\r');
          break;
        case 't':
          aOut.push_back('\t');
          break;
        case 'b':
          aOut.push_back('\b');
          break;
        case 'f':
          aOut.push_back('\f');
          break;
        case 'v':
          aOut.push_back('\v');
          break;
        case '0':
          aOut.push_back('\0');
          break;
        case 'x': {
          if (pos_ + 2 > input_.size()) {
            return false;
          }
          const int h1 = HexDigitValue(Advance());
          const int h2 = HexDigitValue(Advance());
          if (h1 < 0 || h2 < 0) {
            return false;
          }
          aOut.push_back(static_cast<char>((h1 << 4) | h2));
          break;
        }
        case 'u': {
          if (pos_ + 4 > input_.size()) {
            return false;
          }
          int v = 0;
          for (int i = 0; i < 4; ++i) {
            const int h = HexDigitValue(Advance());
            if (h < 0) {
              return false;
            }
            v = (v << 4) | h;
          }
          uint32_t cp = static_cast<uint32_t>(v);
          // Обработка суррогатной пары UTF-16.
          if (cp >= 0xD800u && cp <= 0xDBFFu && pos_ + 6 <= input_.size() &&
              input_[pos_] == '\\' && input_[pos_ + 1] == 'u') {
            size_t saved = pos_;
            pos_ += 2;
            int lo = 0;
            bool ok = true;
            for (int i = 0; i < 4; ++i) {
              const int h = HexDigitValue(Advance());
              if (h < 0) {
                ok = false;
                break;
              }
              lo = (lo << 4) | h;
            }
            if (ok && lo >= 0xDC00 && lo <= 0xDFFF) {
              cp = 0x10000u + (((cp - 0xD800u) << 10) | (static_cast<uint32_t>(lo) - 0xDC00u));
            } else {
              pos_ = saved;
            }
          }
          AppendUtf8CodePoint(aOut, cp);
          break;
        }
        case '\n':
          // Продолжение строки через обратный слэш.
          break;
        case '\r':
          if (Peek() == '\n') {
            Advance();
          }
          break;
        default:
          aOut.push_back(esc);
          break;
      }
    }
    return false;
  }

  bool ParseValue(PrefValue& aOut) {
    if (Eof()) {
      return false;
    }
    const char c = Peek();
    if (c == '"' || c == '\'') {
      std::string str;
      if (!ParseString(str)) {
        return false;
      }
      aOut = PrefValue::MakeString(std::move(str));
      return true;
    }
    if (input_.substr(pos_, 4) == "true" &&
        (pos_ + 4 >= input_.size() ||
         !std::isalnum(static_cast<unsigned char>(input_[pos_ + 4])))) {
      pos_ += 4;
      aOut = PrefValue::MakeBool(true);
      return true;
    }
    if (input_.substr(pos_, 5) == "false" &&
        (pos_ + 5 >= input_.size() ||
         !std::isalnum(static_cast<unsigned char>(input_[pos_ + 5])))) {
      pos_ += 5;
      aOut = PrefValue::MakeBool(false);
      return true;
    }
    // Целое число.
    const size_t start = pos_;
    if (Peek() == '-' || Peek() == '+') {
      ++pos_;
    }
    const size_t digits_start = pos_;
    while (!Eof() && Peek() >= '0' && Peek() <= '9') {
      ++pos_;
    }
    if (pos_ == digits_start) {
      return false;
    }
    const std::string_view token = input_.substr(start, pos_ - start);
    int64_t parsed = 0;
    const auto res = std::from_chars(token.data(), token.data() + token.size(), parsed);
    if (res.ec != std::errc{} || res.ptr != token.data() + token.size()) {
      return false;
    }
    if (parsed < std::numeric_limits<int32_t>::min() ||
        parsed > std::numeric_limits<int32_t>::max()) {
      return false;
    }
    aOut = PrefValue::MakeInt(static_cast<int32_t>(parsed));
    return true;
  }

  std::string_view input_;
  Preferences& prefs_;
  size_t pos_ = 0;
};

// Экранирует строку для вывода в формате JS-литерала prefs.js.
std::string EscapeJsString(std::string_view aInput) {
  std::string out;
  out.reserve(aInput.size() + 8);
  out.push_back('"');
  for (unsigned char c : aInput) {
    switch (c) {
      case '\\':
        out += "\\\\";
        break;
      case '"':
        out += "\\\"";
        break;
      case '\n':
        out += "\\n";
        break;
      case '\r':
        out += "\\r";
        break;
      case '\t':
        out += "\\t";
        break;
      default:
        if (c < 0x20u || c == 0x7Fu) {
          static constexpr char kHex[] = "0123456789abcdef";
          out += "\\x";
          out.push_back(kHex[(c >> 4) & 0x0F]);
          out.push_back(kHex[c & 0x0F]);
        } else {
          out.push_back(static_cast<char>(c));
        }
        break;
    }
  }
  out.push_back('"');
  return out;
}

}  // namespace

bool Preferences::LoadPrefsJs(std::string_view aContent) {
  PrefsJsParser parser(aContent, *this);
  return parser.Parse();
}

bool Preferences::LoadPrefsFile(std::string_view aPath) {
  std::string content;
  if (!ReadFileToString(aPath, content)) {
    return false;
  }
  return LoadPrefsJs(content);
}

std::string Preferences::SerializeUserPrefs() const {
  std::lock_guard<std::mutex> lock(mutex_);

  struct UserEntry {
    std::string_view name;
    const PrefValue* value;
  };
  std::vector<UserEntry> user_entries;
  for (const auto& [name, entry] : entries_) {
    if (entry.user_value.IsValid()) {
      user_entries.push_back(UserEntry{name, &entry.user_value});
    }
  }
  std::sort(user_entries.begin(), user_entries.end(),
            [](const UserEntry& a, const UserEntry& b) { return a.name < b.name; });

  std::string out;
  out += "// Mozilla User Preferences\n\n";
  out += "// DO NOT EDIT THIS FILE.\n";
  out += "//\n";
  out += "// If you make changes to this file while the application is running,\n";
  out += "// the changes will be overwritten when the application exits.\n\n";

  for (const UserEntry& ue : user_entries) {
    out += "user_pref(";
    out += EscapeJsString(ue.name);
    out += ", ";
    switch (ue.value->type) {
      case PrefType::Bool:
        out += (ue.value->bool_value ? "true" : "false");
        break;
      case PrefType::Int:
        out += std::to_string(ue.value->int_value);
        break;
      case PrefType::String:
        out += EscapeJsString(ue.value->string_value);
        break;
      case PrefType::Invalid:
        break;
    }
    out += ");\n";
  }
  return out;
}

}  // namespace platform
