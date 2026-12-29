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

#include <cstdint>
#include <string>
#include <string_view>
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

  chrome::BrowserEngine& mEngine;
  PerformanceProfiler mProfiler;
};

}  // namespace devtools
