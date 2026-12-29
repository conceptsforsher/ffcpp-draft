/* MPL 2.0 - tests/devtools_test
 *
 * Тесты сервера Firefox Remote Debugging Protocol (RDP) и Gecko Profiler:
 *   - кадрирование RDP-пакетов "<len>:<json>"
 *   - RootActor (listTabs, getDeviceDescription)
 *   - InspectorActor (querySelector, getBoxModel, setAttribute, getAccessibilityTree)
 *   - ConsoleActor (evaluateJS, getMessages, clearMessages)
 *   - NetworkMonitorActor, StorageActor и PerformanceProfiler
 */
#include <iostream>
#include <string>

#include "devtools/devtools_server.hpp"

namespace {

int gPassed = 0;
int gFailed = 0;

#define EXPECT_TRUE(cond)                                                  \
  do {                                                                     \
    if (cond) {                                                            \
      ++gPassed;                                                           \
    } else {                                                               \
      ++gFailed;                                                           \
      std::cerr << "[FAIL] " << __FILE__ << ":" << __LINE__ << " " #cond   \
                << "\n";                                                   \
    }                                                                      \
  } while (0)

#define EXPECT_EQ(a, b)                                                    \
  do {                                                                     \
    if ((a) == (b)) {                                                      \
      ++gPassed;                                                           \
    } else {                                                               \
      ++gFailed;                                                           \
      std::cerr << "[FAIL] " << __FILE__ << ":" << __LINE__ << " " #a      \
                << " != " #b << " (" << (a) << " vs " << (b) << ")\n";     \
    }                                                                      \
  } while (0)

void TestRdpFramingAndActors() {
  using namespace devtools;

  // 1. RDP framing round-trip
  std::string raw = R"({"to":"root","type":"getDeviceDescription"})";
  std::string framed = FrameRdpPacket(raw);
  std::string unpacked;
  size_t consumed = 0;
  EXPECT_TRUE(UnframeRdpPacket(framed, unpacked, &consumed));
  EXPECT_EQ(unpacked, raw);
  EXPECT_EQ(consumed, framed.size());

  // 2. Поднимаем BrowserEngine с живой вкладкой и DevToolsServer
  chrome::BrowserEngine engine(800, 600);
  auto* tab = engine.openTab("");
  tab->loadHtml(
      "<!doctype html><html><head><title>DevTools Target</title>"
      "<style>#card { width: 240px; height: 90px; background: #112233; }</style>"
      "</head><body>"
      "<main><div id='card' class='box'>Initial</div><button>Save</button></main>"
      "</body></html>",
      "https://devtools.example.org/app");

  DevToolsServer server(engine);

  // RootActor: getDeviceDescription + listTabs через кадрированный RDP
  std::string devResp = server.handleFramedPacket(framed);
  std::string devJson;
  EXPECT_TRUE(UnframeRdpPacket(devResp, devJson));
  EXPECT_TRUE(devJson.find("\"brandName\":\"Firefox C++\"") != std::string::npos);

  std::string tabsJson = server.handleJsonPacket(R"({"to":"root","type":"listTabs"})");
  EXPECT_TRUE(tabsJson.find("DevTools Target") != std::string::npos);
  EXPECT_TRUE(tabsJson.find("devtools.example.org") != std::string::npos);

  // InspectorActor: querySelector, getBoxModel, setAttribute, getAccessibilityTree
  std::string qResp = server.handleJsonPacket(
      R"({"to":"inspector","type":"querySelector","selector":"#card"})");
  EXPECT_TRUE(qResp.find("\"id\":\"card\"") != std::string::npos);
  EXPECT_TRUE(qResp.find("\"text\":\"Initial\"") != std::string::npos);

  std::string boxResp = server.handleJsonPacket(
      R"({"to":"inspector","type":"getBoxModel","selector":"#card"})");
  EXPECT_TRUE(boxResp.find("\"width\":240") != std::string::npos);
  EXPECT_TRUE(boxResp.find("\"height\":90") != std::string::npos);

  std::string setResp = server.handleJsonPacket(
      R"({"to":"inspector","type":"setAttribute","selector":"#card","name":"data-state","value":"edited"})");
  EXPECT_TRUE(setResp.find("\"ok\":true") != std::string::npos);
  EXPECT_EQ(tab->window().document().getElementById("card")->getAttribute("data-state"), "edited");

  std::string a11yResp = server.handleJsonPacket(
      R"({"to":"inspector","type":"getAccessibilityTree"})");
  EXPECT_TRUE(a11yResp.find("\"name\":\"Save\"") != std::string::npos);

  // PerformanceProfiler + ConsoleActor
  EXPECT_TRUE(server.handleJsonPacket(R"({"to":"profiler","type":"start"})")
                  .find("\"running\":true") != std::string::npos);
  server.profileTabRender(*tab);

  std::string evalResp = server.handleJsonPacket(
      R"({"to":"console","type":"evaluateJS","text":"console.log('rdp-hi'); 6 * 7"})");
  EXPECT_TRUE(evalResp.find("\"ok\":true") != std::string::npos);
  EXPECT_TRUE(evalResp.find("\"result\":\"42\"") != std::string::npos);

  std::string msgsResp = server.handleJsonPacket(
      R"({"to":"console","type":"getMessages"})");
  EXPECT_TRUE(msgsResp.find("rdp-hi") != std::string::npos);

  // Storage & Network actors
  tab->window().localStorage.setItem("theme", "dark");
  std::string stResp = server.handleJsonPacket(R"({"to":"storage","type":"getSummary"})");
  EXPECT_TRUE(stResp.find("\"localStorageKeys\":1") != std::string::npos);

  std::string netResp = server.handleJsonPacket(R"({"to":"network","type":"getRequests"})");
  EXPECT_TRUE(netResp.find("\"requests\":[") != std::string::npos);

  // Gecko Profiler export + статистика фаз
  std::string profResp = server.handleJsonPacket(R"({"to":"profiler","type":"getProfile"})");
  EXPECT_TRUE(profResp.find("\"Style\"") != std::string::npos);
  EXPECT_TRUE(profResp.find("\"Layout\"") != std::string::npos);
  EXPECT_TRUE(profResp.find("\"Composite\"") != std::string::npos);
  EXPECT_TRUE(profResp.find("\"JavaScript\"") != std::string::npos);
  EXPECT_EQ(server.profiler().statsFor(ProfileCategory::Layout).count, size_t{1});
}

}  // namespace

int main() {
  TestRdpFramingAndActors();

  std::cout << "[devtools_test] Passed: " << gPassed << ", Failed: " << gFailed
            << "\n";
  return gFailed == 0 ? 0 : 1;
}
