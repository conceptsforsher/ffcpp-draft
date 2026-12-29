/* MPL 2.0 - platform/io
 *
 * Реализация утилит путей и файлового ввода-вывода для POSIX/Linux.
 */

#include "platform/io/path_utils.hpp"

#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
#include <vector>

namespace platform {

namespace {

std::atomic<uint64_t> g_tmp_counter{1};

void SetError(std::string* aError, const std::string& aMsg) {
  if (aError != nullptr) {
    *aError = aMsg;
  }
}

}  // namespace

std::string JoinPath(std::string_view aBase, std::string_view aPart) {
  if (aBase.empty()) {
    return std::string(aPart);
  }
  if (aPart.empty()) {
    return std::string(aBase);
  }

  const bool base_slash = aBase.back() == '/';
  const bool part_slash = aPart.front() == '/';

  std::string result;
  if (base_slash && part_slash) {
    result.reserve(aBase.size() + aPart.size() - 1);
    result.append(aBase);
    result.append(aPart.substr(1));
  } else if (base_slash || part_slash) {
    result.reserve(aBase.size() + aPart.size());
    result.append(aBase);
    result.append(aPart);
  } else {
    result.reserve(aBase.size() + 1 + aPart.size());
    result.append(aBase);
    result.push_back('/');
    result.append(aPart);
  }
  return result;
}

std::string NormalizePath(std::string_view aPath) {
  if (aPath.empty()) {
    return {};
  }

  // Проверяем на абсолютный путь в начале.
  size_t i = 0;
  std::vector<std::string_view> absolute_prefixes;
  while (i < aPath.size() && aPath[i] == '/') {
    ++i;
  }
  if (i > 0) {
    absolute_prefixes.push_back("");  // Маркер корневого "/".
  }

  std::vector<std::string_view> stack;
  while (i < aPath.size()) {
    size_t start = i;
    while (i < aPath.size() && aPath[i] != '/') {
      ++i;
    }
    std::string_view seg = aPath.substr(start, i - start);
    // Пропускаем повторяющиеся разделители.
    while (i < aPath.size() && aPath[i] == '/') {
      ++i;
    }

    if (seg.empty() || seg == ".") {
      continue;
    }
    if (seg == "..") {
      if (!stack.empty() && stack.back() != "..") {
        stack.pop_back();
      } else if (absolute_prefixes.empty()) {
        // Относительный путь: сохраняем ведущие "..".
        stack.push_back(seg);
      }
      // Для абсолютного пути ".." на корне игнорируется ("/.." == "/").
      continue;
    }
    stack.push_back(seg);
  }

  const bool is_absolute = !absolute_prefixes.empty();
  if (is_absolute && stack.empty()) {
    return "/";
  }
  if (!is_absolute && stack.empty()) {
    return ".";
  }

  std::string result;
  if (is_absolute) {
    result.push_back('/');
  }
  for (size_t idx = 0; idx < stack.size(); ++idx) {
    if (idx > 0) {
      result.push_back('/');
    }
    result.append(stack[idx]);
  }
  return result;
}

bool EnsureDirectory(std::string_view aPath, std::string* aError) {
  if (aPath.empty()) {
    SetError(aError, "EnsureDirectory: empty path");
    return false;
  }

  const std::string normalized = NormalizePath(aPath);
  if (normalized == "/" || normalized == ".") {
    struct stat st {};
    if (::stat(normalized.c_str(), &st) == 0 && S_ISDIR(st.st_mode)) {
      return true;
    }
    return false;
  }

  // Создаём каждый префиксный компонент пути по очереди.
  size_t pos = 0;
  if (normalized[0] == '/') {
    pos = 1;
  }

  while (pos <= normalized.size()) {
    size_t slash = normalized.find('/', pos);
    const std::string prefix = (slash == std::string::npos)
                                   ? normalized
                                   : normalized.substr(0, slash);

    if (!prefix.empty()) {
      if (::mkdir(prefix.c_str(), 0755) != 0) {
        if (errno != EEXIST) {
          SetError(aError, "EnsureDirectory: mkdir failed for '" + prefix +
                               "': " + std::strerror(errno));
          return false;
        }
        struct stat st {};
        if (::stat(prefix.c_str(), &st) != 0 || !S_ISDIR(st.st_mode)) {
          SetError(aError, "EnsureDirectory: path exists but is not a directory: '" +
                               prefix + "'");
          return false;
        }
      }
    }

    if (slash == std::string::npos) {
      break;
    }
    pos = slash + 1;
  }

  return true;
}

bool ReadFileToString(std::string_view aPath, std::string& aOutContent) {
  aOutContent.clear();
  if (aPath.empty()) {
    return false;
  }

  const std::string path_str(aPath);
  std::FILE* fp = std::fopen(path_str.c_str(), "rb");
  if (fp == nullptr) {
    return false;
  }

  char buffer[4096];
  bool ok = true;
  while (true) {
    const size_t n = std::fread(buffer, 1, sizeof(buffer), fp);
    if (n > 0) {
      aOutContent.append(buffer, n);
    }
    if (n < sizeof(buffer)) {
      if (std::ferror(fp) != 0) {
        ok = false;
      }
      break;
    }
  }

  std::fclose(fp);
  if (!ok) {
    aOutContent.clear();
  }
  return ok;
}

bool WriteFileAtomic(std::string_view aPath, std::string_view aContent, std::string* aError) {
  if (aPath.empty()) {
    SetError(aError, "WriteFileAtomic: empty path");
    return false;
  }

  const std::string dst_path(aPath);
  const uint64_t seq = g_tmp_counter.fetch_add(1, std::memory_order_relaxed);
  const std::string tmp_path = dst_path + ".tmp." + std::to_string(::getpid()) + "." +
                               std::to_string(seq);

  const int fd = ::open(tmp_path.c_str(), O_WRONLY | O_CREAT | O_EXCL, 0644);
  if (fd < 0) {
    SetError(aError, "WriteFileAtomic: open failed for '" + tmp_path +
                         "': " + std::strerror(errno));
    return false;
  }

  // Записываем весь буфер с обработкой частичных записей и EINTR.
  size_t written = 0;
  const char* data = aContent.data();
  const size_t total = aContent.size();
  while (written < total) {
    const ssize_t n = ::write(fd, data + written, total - written);
    if (n < 0) {
      if (errno == EINTR) {
        continue;
      }
      const int err = errno;
      ::close(fd);
      ::unlink(tmp_path.c_str());
      SetError(aError, "WriteFileAtomic: write failed: " + std::string(std::strerror(err)));
      return false;
    }
    written += static_cast<size_t>(n);
  }

  if (::fsync(fd) != 0) {
    const int err = errno;
    ::close(fd);
    ::unlink(tmp_path.c_str());
    SetError(aError, "WriteFileAtomic: fsync failed: " + std::string(std::strerror(err)));
    return false;
  }

  if (::close(fd) != 0) {
    const int err = errno;
    ::unlink(tmp_path.c_str());
    SetError(aError, "WriteFileAtomic: close failed: " + std::string(std::strerror(err)));
    return false;
  }

  if (::rename(tmp_path.c_str(), dst_path.c_str()) != 0) {
    const int err = errno;
    ::unlink(tmp_path.c_str());
    SetError(aError, "WriteFileAtomic: rename failed: " + std::string(std::strerror(err)));
    return false;
  }

  return true;
}

std::string GetDefaultProfileDir() {
  if (const char* env = std::getenv("FFCPP_PROFILE_DIR")) {
    if (env[0] != '\0') {
      return NormalizePath(env);
    }
  }
  if (const char* home = std::getenv("HOME")) {
    if (home[0] != '\0') {
      return NormalizePath(JoinPath(home, ".mozilla/firefox/ffcpp-default"));
    }
  }
  if (const char* xdg = std::getenv("XDG_CONFIG_HOME")) {
    if (xdg[0] != '\0') {
      return NormalizePath(JoinPath(xdg, "firefox/ffcpp-default"));
    }
  }
  return NormalizePath("./ffcpp-profile");
}

}  // namespace platform
