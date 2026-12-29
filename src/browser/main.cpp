/* MPL 2.0 - browser/main
 *
 * Графический браузер Firefox-CPP (firefox-browser):
 *   - открывает нативное окно X11 (или Headless с --headless)
 *   - отображает верхнюю панель Firefox Chrome (вкладки, навигация, URL-бар,
 *     горячие клавиши Ctrl+T/W/L/R/+/-/0, Alt+Left/Right)
 *   - поддерживает профиль (--profile), настройки (--user-pref), расширения
 *     (--load-extension) и удалённую отладку (--remote-debugging-port)
 */
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <vector>

#include "chrome/chrome.hpp"
#include "devtools/devtools_server.hpp"
#include "extensions/extension_manager.hpp"
#include "platform/io/path_utils.hpp"

namespace {

bool ParseWindowSize(std::string_view spec, int& w, int& h) {
  auto sep = spec.find_first_of("xX,");
  if (sep == std::string_view::npos) return false;
  w = std::atoi(std::string(spec.substr(0, sep)).c_str());
  h = std::atoi(std::string(spec.substr(sep + 1)).c_str());
  return w >= 320 && h >= 240;
}

void ApplyUserPref(platform::Preferences& prefs, std::string_view kv) {
  auto eq = kv.find('=');
  if (eq == std::string_view::npos || eq == 0) return;
  std::string_view key = kv.substr(0, eq);
  std::string_view val = kv.substr(eq + 1);
  if (val == "true" || val == "false") {
    prefs.SetBool(key, val == "true");
    return;
  }
  char* endPtr = nullptr;
  std::string vs(val);
  long iv = std::strtol(vs.c_str(), &endPtr, 10);
  if (!vs.empty() && endPtr && *endPtr == '\0') {
    prefs.SetInt(key, static_cast<int32_t>(iv));
  } else {
    prefs.SetString(key, val);
  }
}

void PrintBrowserHelp(const char* prog) {
  std::cout << "Usage: " << prog << " [options] [url]\n"
            << "  --url <url>                   Initial URL to open\n"
            << "  --headless                    Run without X11 display\n"
            << "  --window-size <WxH>           Window dimensions (default 1280x800)\n"
            << "  --profile <dir>               Profile directory\n"
            << "  --user-pref <key=val>         Override libpref setting\n"
            << "  --load-extension <dir>        Load unpacked WebExtension\n"
            << "  --remote-debugging-port <p>   Start DevTools RDP TCP server on port <p>\n"
            << "  --screenshot <path.png>       Render and save PNG screenshot\n"
            << "  --version                     Print Firefox-CPP version\n";
}

}  // namespace

int main(int argc, char** argv) {
  std::string initialUrl = "about:home";
  std::string screenshotPath;
  std::string profileDir;
  std::vector<std::string> userPrefs;
  std::vector<std::string> extensionDirs;
  int remoteDebugPort = -1;
  bool headless = false;
  int width = 1280;
  int height = 800;

  for (int i = 1; i < argc; ++i) {
    std::string_view arg(argv[i]);
    if (arg == "--help" || arg == "-h") {
      PrintBrowserHelp(argv[0]);
      return 0;
    } else if (arg == "--headless") {
      headless = true;
    } else if (arg == "--screenshot" && i + 1 < argc) {
      screenshotPath = argv[++i];
    } else if (arg == "--url" && i + 1 < argc) {
      initialUrl = argv[++i];
    } else if (arg == "--profile" && i + 1 < argc) {
      profileDir = argv[++i];
    } else if (arg == "--user-pref" && i + 1 < argc) {
      userPrefs.emplace_back(argv[++i]);
    } else if (arg == "--load-extension" && i + 1 < argc) {
      extensionDirs.emplace_back(argv[++i]);
    } else if (arg == "--remote-debugging-port" && i + 1 < argc) {
      remoteDebugPort = std::atoi(argv[++i]);
    } else if (arg == "--window-size" && i + 1 < argc) {
      if (!ParseWindowSize(argv[++i], width, height)) {
        std::cerr << "Invalid --window-size (expected WxH, min 320x240)\n";
        return 2;
      }
    } else if (arg == "--version") {
      std::cout << "Firefox-CPP Browser 130.0 (Gecko/Stylo/SpiderMonkey-C++/Wasm/WebRender/X11)\n";
      return 0;
    } else if (!arg.empty() && arg[0] != '-') {
      initialUrl = std::string(arg);
    }
  }

  chrome::BrowserChromeWindow browser(width, height, headless);
  if (!profileDir.empty()) {
    browser.engine().loadProfile(profileDir);
  }
  for (const auto& kv : userPrefs) {
    ApplyUserPref(browser.engine().libpref(), kv);
  }

  extensions::ExtensionManager extMgr;
  for (const auto& dir : extensionDirs) {
    std::string manifestText;
    std::string manifestPath = platform::JoinPath(dir, "manifest.json");
    if (!platform::ReadFileToString(manifestPath, manifestText)) {
      std::cerr << "Failed to read extension manifest: " << manifestPath << "\n";
      return 1;
    }
    std::unordered_map<std::string, std::string> files;
    namespace fs = std::filesystem;
    if (fs::exists(dir) && fs::is_directory(dir)) {
      for (const auto& entry : fs::recursive_directory_iterator(dir)) {
        if (!entry.is_regular_file()) continue;
        std::string rel = fs::relative(entry.path(), dir).generic_string();
        std::string content;
        if (platform::ReadFileToString(entry.path().string(), content)) {
          files[rel] = std::move(content);
        }
      }
    }
    std::string extErr;
    if (!extMgr.installFromJson(manifestText, std::move(files), &extErr)) {
      std::cerr << "Failed to install extension: " << extErr << "\n";
      return 1;
    }
  }
  if (extMgr.installedCount() > 0) {
    extMgr.attachToEngine(browser.engine());
  }

  if (!browser.open("Firefox C++")) {
    std::cerr << "Failed to open browser window\n";
    return 1;
  }

  std::unique_ptr<devtools::DevToolsServer> rdpServer;
  std::unique_ptr<devtools::DevToolsTcpServer> rdpTcp;
  if (remoteDebugPort >= 0) {
    rdpServer = std::make_unique<devtools::DevToolsServer>(browser.engine());
    rdpTcp = std::make_unique<devtools::DevToolsTcpServer>(*rdpServer);
    if (rdpTcp->start(static_cast<uint16_t>(remoteDebugPort))) {
      std::cout << "DevTools listening on tcp://127.0.0.1:" << rdpTcp->port()
                << std::endl;
    }
  }

  browser.engine().navigate(initialUrl);
  browser.renderFrame();

  if (!screenshotPath.empty()) {
    if (auto* tab = browser.engine().activeTab()) {
      tab->saveScreenshotPng(screenshotPath);
    }
    if (rdpTcp) rdpTcp->stop();
    if (!profileDir.empty()) browser.engine().saveProfile(profileDir);
    return 0;
  }

  if (headless || std::getenv("DISPLAY") == nullptr) {
    // В неинтерактивном окружении выполняем один цикл событий и выходим чисто.
    browser.stepEvents();
    if (rdpTcp) rdpTcp->stop();
    if (!profileDir.empty()) browser.engine().saveProfile(profileDir);
    return 0;
  }

  // Главный цикл событий 60 FPS для X11-окна.
  while (browser.isOpen()) {
    if (!browser.stepEvents()) break;
    std::this_thread::sleep_for(std::chrono::milliseconds(16));
  }
  if (rdpTcp) rdpTcp->stop();
  if (!profileDir.empty()) browser.engine().saveProfile(profileDir);
  return 0;
}
