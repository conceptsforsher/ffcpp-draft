/* MPL 2.0 - devtools/devtools_server
 *
 * Реализация сервера Firefox Remote Debugging Protocol (RDP) и
 * профилировщика Gecko Profiler (архитектурный перевод devtools/server/actors/
 * и tools/profiler/ из Mozilla Firefox):
 *   - Кадрирование RDP-пакетов формата "<byteLength>:<jsonPayload>"
 *   - RootActor (listTabs, getDeviceDescription)
 *   - InspectorActor (getDocument, querySelector, getBoxModel, getComputedStyle,
 *     setAttribute, getAccessibilityTree)
 *   - ConsoleActor (evaluateJS, getMessages, clearMessages)
 *   - NetworkMonitorActor (getRequests, getSummary — статус, байты, кэш, трекеры)
 *   - StorageActor (getLocalStorage, getSessionStorage, getCookies, getCacheStats)
 *   - PerformanceProfiler (маркеры фаз Parse/Style/Layout/Paint/Script/Network,
 *     статистика p50/p95/max и экспорт профиля Gecko Profiler JSON)
 */
#pragma once

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "chrome/chrome.hpp"

namespace devtools {

// Категория маркера Gecko Profiler.
enum class ProfileCategory : uint8_t {
  Parse = 0,
  Style,
  Layout,
  Paint,
  Composite,
  JavaScript,
  Network,
  Gc,
};

struct ProfileMarker {
  ProfileCategory category{ProfileCategory::Layout};
  std::string name;
  double startMs{0.0};
  double durationMs{0.0};
  std::string detail;
};

struct ProfileCategoryStats {
  size_t count{0};
  double totalMs{0.0};
  double p50Ms{0.0};
  double p95Ms{0.0};
  double maxMs{0.0};
};

// Профилировщик производительности (аналог tools/profiler/).
class PerformanceProfiler {
 public:
  void start();
  void stop();
  bool running() const noexcept { return mRunning; }
  void clear();

  void recordMarker(ProfileCategory cat, std::string name,
                    double startMs, double durationMs, std::string detail = "");

  const std::vector<ProfileMarker>& markers() const noexcept { return mMarkers; }
  ProfileCategoryStats statsFor(ProfileCategory cat) const;
  std::string exportGeckoProfileJson() const;

 private:
  bool mRunning{false};
  std::vector<ProfileMarker> mMarkers;
};

// Кодирование и декодирование пакетов Firefox RDP ("<len>:<json>").
std::string FrameRdpPacket(std::string_view jsonPayload);
bool UnframeRdpPacket(std::string_view framed, std::string& outJson,
                      size_t* bytesConsumed = nullptr);

// Состояние отладчика JavaScript (аналог devtools/server/actors/thread.js).
struct DebuggerBreakpoint {
  uint32_t id{0};
  std::string sourceId;
  int line{1};
  std::string condition;
  uint32_t hitCount{0};
};

struct DebuggerFrame {
  int index{0};
  std::string sourceId;
  int line{1};
  std::string functionName{"<global>"};
  std::string sourceText;
};

struct DebuggerState {
  bool paused{false};
  std::string pauseReason;
  std::string activeSourceId;
  int currentLine{0};
  std::vector<std::string> pendingLines;
  size_t nextLineIndex{0};
  uint32_t nextBreakpointId{1};
  std::vector<DebuggerBreakpoint> breakpoints;
  std::vector<DebuggerFrame> frames;
};

// Сервер DevTools RDP с набором акторов поверх BrowserEngine.
class DevToolsServer {
 public:
  explicit DevToolsServer(chrome::BrowserEngine& engine);

  // Обработка одного JSON-запроса RDP {"to":"...","type":"...",...} -> JSON-ответ.
  std::string handleJsonPacket(std::string_view requestJson);

  // Обработка кадрированного RDP-пакета "<len>:<json>" -> "<len>:<json>".
  std::string handleFramedPacket(std::string_view framedRequest);

  // Профилированное обновление вкладки (замеряет Style/Layout/Composite и пишет маркеры).
  void profileTabRender(chrome::BrowserTab& tab);

  PerformanceProfiler& profiler() noexcept { return mProfiler; }
  const PerformanceProfiler& profiler() const noexcept { return mProfiler; }

 private:
  std::string HandleRoot(const std::string& type);
  std::string HandleInspector(const std::string& type, js::Runtime& rt,
                              js::JsObject* req, chrome::BrowserTab* tab);
  std::string HandleConsole(const std::string& type, js::Runtime& rt,
                            js::JsObject* req, chrome::BrowserTab* tab);
  std::string HandleNetwork(const std::string& type);
  std::string HandleStorage(const std::string& type, chrome::BrowserTab* tab);
  std::string HandleProfiler(const std::string& type);
  std::string HandleDebugger(const std::string& type, js::Runtime& rt,
                             js::JsObject* req, chrome::BrowserTab* tab);
  std::string HandleStyleEditor(const std::string& type, js::Runtime& rt,
                                js::JsObject* req, chrome::BrowserTab* tab);
  std::string HandleMemory(const std::string& type, chrome::BrowserTab* tab);

  chrome::BrowserEngine& mEngine;
  PerformanceProfiler mProfiler;
  DebuggerState mDebugger;
};

// Сетевой TCP-сервер Firefox Remote Debugging Protocol (аналог nsIServerSocket +
// devtools/shared/transport/socket-listener.js).
class DevToolsTcpServer {
 public:
  explicit DevToolsTcpServer(DevToolsServer& server);
  ~DevToolsTcpServer();

  DevToolsTcpServer(const DevToolsTcpServer&) = delete;
  DevToolsTcpServer& operator=(const DevToolsTcpServer&) = delete;

  // Запуск прослушивания на bindHost:port (port=0 выбирает свободный эфемерный порт).
  bool start(uint16_t port = 0, std::string_view bindHost = "127.0.0.1");
  void stop();

  bool running() const noexcept { return mRunning.load(); }
  uint16_t port() const noexcept { return mPort; }
  size_t handledRequests() const noexcept { return mHandledRequests.load(); }

 private:
  void AcceptLoop();
  void ServeClient(int clientFd);

  DevToolsServer& mServer;
  std::mutex mServerMutex;
  int mListenFd{-1};
  uint16_t mPort{0};
  std::atomic<bool> mStop{false};
  std::atomic<bool> mRunning{false};
  std::atomic<size_t> mHandledRequests{0};
  std::thread mThread;
};

}  // namespace devtools
