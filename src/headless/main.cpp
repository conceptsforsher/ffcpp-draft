/* MPL 2.0 - headless/main
 *
 * Автономный консольный бинарь firefox-headless:
 *   --url <url>                URL для загрузки (http/https/file/data/about)
 *   --window-size <WxH>        размер вьюпорта (по умолчанию 1280x720)
 *   --screenshot <file.png>    сохранить PNG или PPM скриншот страницы
 *   --dump-dom                 вывести финальный HTML после выполнения JS
 *   --eval-js <script>         выполнить JS в контексте страницы
 *   --dump-console             вывести журнал console.log
 *   --dump-network             вывести журнал сетевых запросов
 *   --version / --help         справка и версия
 */
#include <cstdlib>
#include <iostream>
#include <string>
#include <string_view>

#include "chrome/chrome.hpp"

namespace {

void PrintUsage(const char* prog) {
  std::cout << "Usage: " << prog << " [options] [url]\n"
            << "  --url <url>              Target URL (http, https, file, data, about)\n"
            << "  --window-size <WxH>      Viewport size (default 1280x720)\n"
            << "  --screenshot <path>      Save rendered PNG (.png) or PPM (.ppm)\n"
            << "  --dump-dom               Print serialized DOM after scripts\n"
            << "  --eval-js <expr>         Evaluate JavaScript and print result\n"
            << "  --dump-console           Print console.log entries\n"
            << "  --dump-network           Print Necko network request log\n"
            << "  --version                Print Firefox C++ engine version\n";
}

bool ParseSize(std::string_view spec, int& w, int& h) {
  auto x = spec.find_first_of("xX,");
  if (x == std::string_view::npos) return false;
  w = std::atoi(std::string(spec.substr(0, x)).c_str());
  h = std::atoi(std::string(spec.substr(x + 1)).c_str());
  return w > 0 && h > 0;
}

}  // namespace

int main(int argc, char** argv) {
  std::string url = "about:home";
  std::string screenshotPath;
  std::string evalScript;
  bool dumpDom = false;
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
      std::cout << "Firefox-CPP Headless 128.0 (Gecko/Stylo/SpiderMonkey-C++/WebRender/SWGL)\n";
      return 0;
    } else if (arg == "--url" && i + 1 < argc) {
      url = argv[++i];
    } else if (arg == "--window-size" && i + 1 < argc) {
      if (!ParseSize(argv[++i], width, height)) {
        std::cerr << "Invalid --window-size format (expected WxH)\n";
        return 2;
      }
    } else if (arg == "--screenshot" && i + 1 < argc) {
      screenshotPath = argv[++i];
    } else if (arg == "--eval-js" && i + 1 < argc) {
      evalScript = argv[++i];
    } else if (arg == "--dump-dom") {
      dumpDom = true;
    } else if (arg == "--dump-console") {
      dumpConsole = true;
    } else if (arg == "--dump-network") {
      dumpNetwork = true;
    } else if (!arg.empty() && arg[0] != '-') {
      url = std::string(arg);
    }
  }

  chrome::BrowserEngine engine(width, height);
  auto* tab = engine.openTab("");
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

  return 0;
}
