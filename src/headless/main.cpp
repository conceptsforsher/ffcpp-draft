/* MPL 2.0 - headless/main
 *
 * Автономный консольный бинарь firefox-headless (Firefox-CPP 130.0):
 *   --url <url>                 URL для загрузки (http/https/file/data/about)
 *   --window-size <WxH>         размер вьюпорта (по умолчанию 1280x720)
 *   --profile <dir>             каталог профиля (prefs.js + sessionstore.json)
 *   --user-pref <key=val>       установить настройку libpref перед запуском
 *   --load-extension <dir>      загрузить WebExtension (manifest.json + скрипты)
 *   --screenshot <file.png>     сохранить PNG или PPM скриншот страницы
 *   --dump-dom                  вывести финальный HTML после выполнения JS
 *   --dump-a11y                 вывести дерево доступности (Accessibility Tree JSON)
 *   --eval-js <script>          выполнить JS в контексте страницы
 *   --rdp-command <json>        выполнить команду Firefox DevTools RDP
 *   --dump-console              вывести журнал console.log
 *   --dump-network              вывести журнал сетевых запросов Necko
 *   --version / --help          справка и версия
 */
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <filesystem>
#include <iostream>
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

std::atomic<bool> gInterrupted{false};

void OnSignalStop(int) {
  gInterrupted.store(true);
}

void PrintUsage(const char* prog) {
  std::cout << "Usage: " << prog << " [options] [url]\n"
            << "  --url <url>                   Target URL (http, https, file, data, about)\n"
            << "  --window-size <WxH>           Viewport size (default 1280x720)\n"
            << "  --profile <dir>               Profile directory (prefs/session/places/cookies)\n"
            << "  --user-pref <key=val>         Override libpref preference\n"
            << "  --load-extension <dir>        Load unpacked WebExtension directory\n"
            << "  --screenshot <path>           Save rendered PNG (.png) or PPM (.ppm)\n"
            << "  --print-to-pdf <path.pdf>     Export rendered page as vector PDF 1.4\n"
            << "  --reader-mode                 Transform page into Firefox Reader View\n"
            << "  --download <path>             Download URL payload to file via DownloadManager\n"
            << "  --dump-dom                    Print serialized DOM after scripts\n"
            << "  --dump-a11y                   Print W3C Accessibility Tree JSON\n"
            << "  --eval-js <expr>              Evaluate JavaScript and print result\n"
            << "  --rdp-command <json>          Execute DevTools RDP JSON request\n"
            << "  --remote-debugging-port <p>   Listen for Firefox RDP over TCP on 127.0.0.1:<p>\n"
            << "  --dump-console                Print console.log entries\n"
            << "  --dump-network                Print Necko network request log\n"
            << "  --version                     Print Firefox C++ engine version\n";
}

bool ParseSize(std::string_view spec, int& w, int& h) {
  auto x = spec.find_first_of("xX,");
  if (x == std::string_view::npos) return false;
  w = std::atoi(std::string(spec.substr(0, x)).c_str());
  h = std::atoi(std::string(spec.substr(x + 1)).c_str());
  return w > 0 && h > 0;
}

void ApplyCliPref(platform::Preferences& prefs, std::string_view kv) {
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

}  // namespace

int main(int argc, char** argv) {
  std::string url = "about:home";
  std::string screenshotPath;
  std::string pdfPath;
  std::string evalScript;
  std::string profileDir;
  std::string rdpCommand;
  std::string downloadPath;
  int remoteDebugPort = -1;
  int remoteDebugMaxRequests = 0;
  std::vector<std::string> userPrefs;
  std::vector<std::string> extensionDirs;
  bool readerMode = false;
  bool dumpDom = false;
  bool dumpA11y = false;
  bool dumpConsole = false;
  bool dumpNetwork = false;
  int width = 1280;
  int height = 720;

  for (int i = 1; i < argc; ++i) {
    std::string_view arg(argv[i]);
    if (arg == "--help" || arg == "-h") {
      PrintUsage(argv[0]);
      return 0;
    } else if (arg == "--version" || arg == "-v") {
      std::cout << "Firefox-CPP Headless 130.0 (Gecko/Stylo/SpiderMonkey-C++/Wasm/WebRender/FreeType2)\n";
      return 0;
    } else if (arg == "--url" && i + 1 < argc) {
      url = argv[++i];
    } else if (arg == "--window-size" && i + 1 < argc) {
      if (!ParseSize(argv[++i], width, height)) {
        std::cerr << "Invalid --window-size format (expected WxH)\n";
        return 2;
      }
    } else if (arg == "--profile" && i + 1 < argc) {
      profileDir = argv[++i];
    } else if (arg == "--user-pref" && i + 1 < argc) {
      userPrefs.emplace_back(argv[++i]);
    } else if (arg == "--load-extension" && i + 1 < argc) {
      extensionDirs.emplace_back(argv[++i]);
    } else if (arg == "--screenshot" && i + 1 < argc) {
      screenshotPath = argv[++i];
    } else if (arg == "--print-to-pdf" && i + 1 < argc) {
      pdfPath = argv[++i];
    } else if (arg == "--reader-mode") {
      readerMode = true;
    } else if (arg == "--eval-js" && i + 1 < argc) {
      evalScript = argv[++i];
    } else if (arg == "--rdp-command" && i + 1 < argc) {
      rdpCommand = argv[++i];
    } else if (arg == "--remote-debugging-port" && i + 1 < argc) {
      remoteDebugPort = std::atoi(argv[++i]);
    } else if (arg == "--remote-debugging-max-requests" && i + 1 < argc) {
      remoteDebugMaxRequests = std::atoi(argv[++i]);
    } else if (arg == "--download" && i + 1 < argc) {
      downloadPath = argv[++i];
    } else if (arg == "--dump-dom") {
      dumpDom = true;
    } else if (arg == "--dump-a11y") {
      dumpA11y = true;
    } else if (arg == "--dump-console") {
      dumpConsole = true;
    } else if (arg == "--dump-network") {
      dumpNetwork = true;
    } else if (!arg.empty() && arg[0] != '-') {
      url = std::string(arg);
    }
  }

  chrome::BrowserEngine engine(width, height);

  // Загрузка полного профиля (prefs.js, sessionstore.json, places.json, cookies.json)
  if (!profileDir.empty()) {
    engine.loadProfile(profileDir);
  }
  for (const auto& kv : userPrefs) {
    ApplyCliPref(engine.libpref(), kv);
  }

  // Загрузка распакованных WebExtensions
  extensions::ExtensionManager extMgr;
  for (const auto& dir : extensionDirs) {
    std::string manifestPath = platform::JoinPath(dir, "manifest.json");
    std::string manifestText;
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
    extMgr.attachToEngine(engine);
  }

  if (!downloadPath.empty()) {
    auto dl = engine.downloadUrl(url, downloadPath);
    if (dl.state != chrome::DownloadState::Completed) {
      std::cerr << "Download failed: " << dl.error << "\n";
      return 1;
    }
    std::cout << "Downloaded " << dl.bytesReceived << " bytes (" << dl.mimeType
              << ") to " << dl.targetPath << "\n";
    if (!profileDir.empty()) {
      engine.saveProfile(profileDir);
    }
    return 0;
  }

  auto* tab = engine.tabs().empty() ? engine.openTab("") : engine.activeTab();
  auto nav = engine.navigate(url, tab);
  if (!nav.ok) {
    std::cerr << "Navigation failed: " << nav.error << "\n";
    return 1;
  }

  if (!evalScript.empty()) {
    auto res = tab->evalJs(evalScript, true);
    if (!res.ok) {
      std::cerr << "JS Error: " << res.error << "\n";
      return 1;
    }
    std::cout << res.value.toString() << "\n";
  }

  if (!rdpCommand.empty()) {
    devtools::DevToolsServer rdp(engine);
    std::cout << rdp.handleJsonPacket(rdpCommand) << "\n";
  }

  if (remoteDebugPort >= 0) {
    devtools::DevToolsServer rdp(engine);
    devtools::DevToolsTcpServer tcp(rdp);
    if (!tcp.start(static_cast<uint16_t>(remoteDebugPort))) {
      std::cerr << "Failed to start DevTools TCP server on port " << remoteDebugPort << "\n";
      return 1;
    }
    std::cout << "DevTools listening on tcp://127.0.0.1:" << tcp.port() << std::endl;
    std::signal(SIGINT, OnSignalStop);
    std::signal(SIGTERM, OnSignalStop);
    while (!gInterrupted.load()) {
      if (remoteDebugMaxRequests > 0 &&
          static_cast<int>(tcp.handledRequests()) >= remoteDebugMaxRequests) {
        break;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(15));
    }
    tcp.stop();
  }

  if (readerMode) {
    auto art = tab->extractReaderArticle();
    std::string readerHtml =
        chrome::ReaderModeExtractor::renderAboutReaderHtml(art, nav.finalUrl);
    tab->loadHtml(readerHtml, "about:reader?url=" + nav.finalUrl, {}, false);
  }

  if (!pdfPath.empty()) {
    if (!tab->exportPdf(pdfPath)) {
      std::cerr << "Failed to export PDF to: " << pdfPath << "\n";
      return 1;
    }
  }

  if (!screenshotPath.empty()) {
    bool isPpm = screenshotPath.size() >= 4 &&
                 screenshotPath.compare(screenshotPath.size() - 4, 4, ".ppm") == 0;
    bool saved = isPpm ? tab->saveScreenshotPpm(screenshotPath)
                       : tab->saveScreenshotPng(screenshotPath);
    if (!saved) {
      std::cerr << "Failed to save screenshot to: " << screenshotPath << "\n";
      return 1;
    }
  }

  if (dumpDom) {
    std::cout << tab->dumpDom() << "\n";
  }

  if (dumpA11y) {
    std::cout << tab->dumpAccessibilityTreeJson() << "\n";
  }

  if (dumpConsole) {
    for (const auto& line : tab->window().consoleLogs) {
      std::cout << "[console] " << line << "\n";
    }
  }

  if (dumpNetwork) {
    for (const auto& req : engine.networkLog()) {
      std::cout << "[net] " << req.method << " " << req.url << " -> "
                << req.status << " (" << req.bytesReceived << "B)\n";
    }
  }

  if (!profileDir.empty()) {
    engine.saveProfile(profileDir);
  }

  return 0;
}
