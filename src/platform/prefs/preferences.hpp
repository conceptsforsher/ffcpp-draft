/* MPL 2.0 - platform/prefs
 *
 * C++20 translation of Gecko's modules/libpref/Preferences.{h,cpp}.
 * Реализует сервис настроек с раздельным хранением значений по умолчанию и
 * пользовательских значений, блокировками (lockPref), наблюдателями по
 * префиксам, парсером и сериализатором prefs.js.
 */
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace platform {

// Тип значения настройки (соответствует PrefType в Gecko libpref).
enum class PrefType : uint8_t {
  Invalid = 0,
  String = 1,
  Int = 2,
  Bool = 3,
};

class PrefsJsParser;

// Универсальное хранилище значения настройки определённого типа.
struct PrefValue {
  PrefType type = PrefType::Invalid;
  bool bool_value = false;
  int32_t int_value = 0;
  std::string string_value;

  static PrefValue MakeBool(bool aValue);
  static PrefValue MakeInt(int32_t aValue);
  static PrefValue MakeString(std::string aValue);

  bool IsValid() const noexcept { return type != PrefType::Invalid; }
  bool AsBool(bool& aOut) const noexcept;
  bool AsInt(int32_t& aOut) const noexcept;
  bool AsString(std::string& aOut) const;

  bool operator==(const PrefValue& aOther) const noexcept;
  bool operator!=(const PrefValue& aOther) const noexcept { return !(*this == aOther); }
};

// Сервис настроек (аналог mozilla::Preferences / nsIPrefBranch).
// Потокобезопасен: все методы защищены внутренним мьютексом, а вызовы
// наблюдателей производятся вне блокировки.
class Preferences {
 public:
  // Callback наблюдателя, вызывается при изменении настройки с префиксом.
  using PrefObserver = std::function<void(std::string_view aPrefName)>;

  // Идентификатор зарегистрированного наблюдателя.
  using ObserverId = uint64_t;

  // Создаёт сервис настроек и загружает стандартные значения Firefox по умолчанию.
  Preferences();

  Preferences(const Preferences&) = delete;
  Preferences& operator=(const Preferences&) = delete;

  // Загружает встроенный набор стандартных настроек Firefox по умолчанию.
  void LoadStandardDefaults();

  // --- Чтение эффективных значений ---

  bool GetBool(std::string_view aName, bool aDefault = false) const;
  int32_t GetInt(std::string_view aName, int32_t aDefault = 0) const;
  std::string GetString(std::string_view aName, std::string_view aDefault = "") const;

  // Строгие варианты чтения с возвратом false при отсутствии/несовпадении типа.
  bool TryGetBool(std::string_view aName, bool& aOut) const;
  bool TryGetInt(std::string_view aName, int32_t& aOut) const;
  bool TryGetString(std::string_view aName, std::string& aOut) const;

  // Типы эффективного, дефолтного и пользовательского значений.
  PrefType GetPrefType(std::string_view aName) const;
  PrefType GetDefaultType(std::string_view aName) const;
  PrefType GetUserType(std::string_view aName) const;

  // Наличие пользовательского/дефолтного значения.
  bool HasUserValue(std::string_view aName) const;
  bool HasDefaultValue(std::string_view aName) const;
  bool HasPref(std::string_view aName) const;

  // --- Запись пользовательских значений (user_pref) ---
  // Возвращает false, если настройка заблокирована.

  bool SetBool(std::string_view aName, bool aValue);
  bool SetInt(std::string_view aName, int32_t aValue);
  bool SetString(std::string_view aName, std::string_view aValue);

  // --- Запись значений по умолчанию (pref) ---
  // Возвращает false, если настройка заблокирована.

  bool SetDefaultBool(std::string_view aName, bool aValue);
  bool SetDefaultInt(std::string_view aName, int32_t aValue);
  bool SetDefaultString(std::string_view aName, std::string_view aValue);

  // --- Управление пользовательским значением и блокировкой ---

  // Удаляет пользовательское значение (возвращает true, если оно было или
  // настройка не заблокирована; false при заблокированной настройке).
  bool ClearUserPref(std::string_view aName);

  // Блокирует настройку: дальнейшие изменения пользовательского и дефолтного
  // значений запрещены, а эффективное значение фиксируется на дефолтном.
  bool LockPref(std::string_view aName);

  // Снимает блокировку настройки.
  bool UnlockPref(std::string_view aName);

  bool IsLocked(std::string_view aName) const;

  // --- Перечисление настроек ---

  // Возвращает отсортированный список имён настроек, начинающихся с префикса.
  std::vector<std::string> GetChildList(std::string_view aPrefix) const;

  // Возвращает отсортированный список всех известных имён настроек.
  std::vector<std::string> GetAllPrefNames() const;

  // --- Наблюдатели по префиксам ---

  // Регистрирует наблюдателя за изменениями настроек, чьё имя попадает под
  // префикс (либо равно ему, либо начинается с "<prefix>." или "<prefix>",
  // если префикс уже оканчивается на '.'). Пустой префикс наблюдает все.
  ObserverId AddObserver(std::string_view aPrefix, PrefObserver aObserver);

  // Удаляет всех наблюдателей с указанным префиксом; возвращает их число.
  size_t RemoveObserver(std::string_view aPrefix);

  // Удаляет наблюдателя по идентификатору.
  bool RemoveObserverById(ObserverId aId);

  // --- Загрузка и сохранение prefs.js ---

  // Разбирает содержимое prefs.js (поддерживает pref, user_pref, lockPref,
  // unlockPref, sticky_pref, комментарии //, /* */, # и JS-экранирование строк).
  // Возвращает true при успешном разборе без синтаксических ошибок.
  bool LoadPrefsJs(std::string_view aContent);

  // Читает файл prefs.js с диска и загружает его.
  bool LoadPrefsFile(std::string_view aPath);

  // Сериализует все пользовательские значения (user_pref) в формат prefs.js.
  std::string SerializeUserPrefs() const;

  // Сбрасывает все настройки в пустое состояние (без стандартных дефолтов).
  void ClearAll();

 private:
  struct PrefEntry {
    PrefValue default_value;
    PrefValue user_value;
    bool locked = false;
  };

  struct ObserverEntry {
    ObserverId id = 0;
    std::string prefix;
    PrefObserver callback;
  };

  PrefValue GetEffectiveValueLocked(const PrefEntry& aEntry) const noexcept;

  static bool PrefixMatches(std::string_view aPrefix, std::string_view aPrefName) noexcept;

  // Вспомогательные операции без блокировки (вызываются под mutex_).
  bool SetValueLocked(std::string_view aName, const PrefValue& aValue, bool aIsUser,
                      std::vector<std::string>& aChanged);
  bool ClearUserPrefLocked(std::string_view aName, std::vector<std::string>& aChanged);
  bool LockPrefLocked(std::string_view aName, std::vector<std::string>& aChanged);
  bool UnlockPrefLocked(std::string_view aName, std::vector<std::string>& aChanged);
  void SetDefaultIfAbsentLocked(std::string_view aName, PrefValue aValue);

  // Тихие операции для парсера prefs.js (без вызова наблюдателей во время загрузки).
  void SetDefaultFromParser(std::string_view aName, const PrefValue& aValue);
  void SetUserFromParser(std::string_view aName, const PrefValue& aValue);
  bool HasDefaultFromParser(std::string_view aName) const;

  friend class PrefsJsParser;

  void NotifyObservers(const std::vector<std::string>& aChangedNames) const;

  mutable std::mutex mutex_;
  std::unordered_map<std::string, PrefEntry> entries_;
  std::vector<ObserverEntry> observers_;
  ObserverId next_observer_id_ = 1;
};

// Возвращает таблицу стандартных настроек Firefox по умолчанию (имя, значение).
std::vector<std::pair<std::string, PrefValue>> GetStandardDefaultPrefs();

}  // namespace platform
