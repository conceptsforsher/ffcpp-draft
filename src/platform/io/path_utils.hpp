/* MPL 2.0 - platform/io
 *
 * Утилиты файловой системы и обработки путей (аналог профильных утилит Gecko:
 * nsIFile, NS_NewLocalFile, копирование/атомарная запись настроек профиля).
 */
#pragma once

#include <string>
#include <string_view>

namespace platform {

// Склеивает два сегмента пути, нормализуя стык (без дублирующего разделителя).
std::string JoinPath(std::string_view aBase, std::string_view aPart);

// Лексикографически нормализует POSIX-путь: убирает пустые сегменты, "." и
// разрешает "..", сохраняя корневой "/" или ведущие "../" относительного пути.
std::string NormalizePath(std::string_view aPath);

// Рекурсивно создаёт директорию (аналог mkdir -p). Возвращает true, если
// директория существует или была успешно создана.
bool EnsureDirectory(std::string_view aPath, std::string* aError = nullptr);

// Читает весь файл в бинарном режиме. При ошибке возвращает false и очищает aOutContent.
bool ReadFileToString(std::string_view aPath, std::string& aOutContent);

// Атомарно записывает данные в файл: пишет во временный файл в том же каталоге,
// сбрасывает на диск (fsync) и переименовывает (rename) поверх целевого пути.
bool WriteFileAtomic(std::string_view aPath, std::string_view aContent,
                     std::string* aError = nullptr);

// Возвращает путь каталога профиля по умолчанию. Учитывает переменную окружения
// FFCPP_PROFILE_DIR, затем HOME (~/.mozilla/firefox/ffcpp-default), а при её
// отсутствии — XDG_CONFIG_HOME или относительный каталог "./ffcpp-profile".
std::string GetDefaultProfileDir();

}  // namespace platform
