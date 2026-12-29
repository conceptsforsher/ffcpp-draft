/* MPL 2.0 - chrome/fission_content_process
 *
 * Реализация мультипроцессной архитектуры Firefox Electrolysis (e10s) / Fission
 * с изоляцией сайтов по процессам (архитектурный перевод dom/ipc/ContentParent.cpp,
 * ContentChild.cpp и ProcessPriorityManager.cpp):
 *   - Изолированные OS-процессы контента через fork()
 *   - Двунаправленный бинарный протокол PContent поверх AF_UNIX + Pickle
 *   - Передача отрендеренных RGBA8-кадров через SharedMemory (memfd_create + mmap)
 *     с нулевым копированием по сокету
 *   - Изоляция каждого процесса контента через Linux seccomp-bpf + PR_SET_NO_NEW_PRIVS
 *   - FissionSiteIsolationManager: пул процессов по ключу сайта (scheme + eTLD+1)
 */
#pragma once

#include <sys/types.h>

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>

#include "chrome/chrome.hpp"
#include "ipc/ipc.hpp"
#include "webrender/swgl.hpp"

namespace chrome::fission {

// Типы сообщений протокола IPDL PContent.
enum class PContentMsg : uint16_t {
  LoadHtml = 1,
  LoadHtmlReply = 2,
  EvalJs = 3,
  EvalJsReply = 4,
  ProbeSandbox = 5,
  ProbeSandboxReply = 6,
  Shutdown = 7,
  ShutdownReply = 8,
};

struct RemoteLoadResult {
  bool ok{false};
  std::string title;
  int32_t childPid{0};
  bool seccompActive{false};
  int32_t fbWidth{0};
  int32_t fbHeight{0};
  std::string error;
};

struct RemoteJsResult {
  bool ok{false};
  std::string value;
  std::string error;
};

// Изолированный дочерний процесс контента (аналог mozilla::dom::ContentParent).
class ContentProcess {
 public:
  ContentProcess() = default;
  ~ContentProcess();

  ContentProcess(const ContentProcess&) = delete;
  ContentProcess& operator=(const ContentProcess&) = delete;

  // Запуск дочернего процесса контента (fork + SharedMemory + seccomp-bpf).
  bool spawn(std::string siteKey, int viewportW, int viewportH,
             bool enforceSeccomp = true);

  bool isAlive() const noexcept { return mChildPid > 0 && mChannel.valid(); }
  pid_t childPid() const noexcept { return mChildPid; }
  const std::string& siteKey() const noexcept { return mSiteKey; }
  int viewportWidth() const noexcept { return mWidth; }
  int viewportHeight() const noexcept { return mHeight; }

  // Удалённая загрузка HTML/CSS/JS и рендеринг кадра в SharedMemory.
  RemoteLoadResult loadHtml(std::string_view html, std::string_view url);

  // Удалённое выполнение JS в дочернем процессе с перерисовкой в SharedMemory.
  RemoteJsResult evalJs(std::string_view code);

  // Проверка изнутри дочернего процесса, что seccomp-bpf реально блокирует execve() с EPERM.
  bool probeSandboxBlocksExecve();

  // Прямое чтение пикселя отрендеренного дочерним процессом кадра из SharedMemory!
  webrender::ColorU readSharedPixel(int x, int y) const noexcept;

  // Корректная остановка дочернего процесса и сборка статуса через waitpid().
  void shutdown();

 private:
  static void RunChildLoop(ipc::UnixSocketChannel channel,
                           ipc::SharedMemory shm,
                           int width, int height,
                           bool enforceSeccomp);

  std::string mSiteKey;
  int mWidth{0};
  int mHeight{0};
  pid_t mChildPid{-1};
  ipc::UnixSocketChannel mChannel;
  ipc::SharedMemory mShm;
};

// Менеджер изоляции сайтов Fission: каждому сайту (scheme://host) — свой OS-процесс.
class FissionSiteIsolationManager {
 public:
  FissionSiteIsolationManager(int viewportW = 640, int viewportH = 480,
                              bool enforceSeccomp = true);
  ~FissionSiteIsolationManager();

  // Вычисление ключа изоляции сайта для URL.
  static std::string siteKeyForUrl(std::string_view url);

  // Получение существующего или запуск нового изолированного процесса контента для URL.
  ContentProcess* processForUrl(std::string_view url);

  size_t activeProcessCount() const noexcept { return mProcesses.size(); }
  void shutdownAll();

 private:
  int mViewportW{640};
  int mViewportH{480};
  bool mEnforceSeccomp{true};
  std::unordered_map<std::string, std::unique_ptr<ContentProcess>> mProcesses;
};

}  // namespace chrome::fission
