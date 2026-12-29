/* MPL 2.0 - browser/main
 *
 * Графический браузер Firefox-CPP (firefox-browser):
 *   - открывает нативное окно X11 (или Headless с --headless)
 *   - отображает верхнюю панель Firefox Chrome (вкладки, навигация, URL-бар)
 *     и содержимое веб-страниц через Necko -> DOM -> JS -> Stylo -> Layout -> WebRender
 */
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <string>
#include <string_view>
#include <thread>

#include "chrome/chrome.hpp"

int main(int argc, char** argv) {
  std::string initialUrl = "about:home";
  std::string screenshotPath;
  bool headless = false;
  int width = 1280;
  int height = 800;

  for (int i = 1; i < argc; ++i) {
    std::string_view arg(argv[i]);
    if (arg == "--headless") {
      headless = true;
    } else if (arg == "--screenshot" && i + 1 < argc) {
      screenshotPath = argv[++i];
    } else if (arg == "--url" && i + 1 < argc) {
      initialUrl = argv[++i];
    } else if (arg == "--version") {
      std::cout << "Firefox-CPP Browser 130.0 (Gecko/Stylo/SpiderMonkey-C++/Wasm/WebRender/X11)\n";
      return 0;
    } else if (!arg.empty() && arg[0] != '-') {
      initialUrl = std::string(arg);
    }
  }

  chrome::BrowserChromeWindow browser(width, height, headless);
  if (!browser.open("Firefox C++")) {
    std::cerr << "Failed to open browser window\n";
    return 1;
  }

  browser.engine().navigate(initialUrl);
  browser.renderFrame();

  if (!screenshotPath.empty()) {
    if (auto* tab = browser.engine().activeTab()) {
      tab->saveScreenshotPng(screenshotPath);
    }
    return 0;
  }

  if (headless || std::getenv("DISPLAY") == nullptr) {
    // В неинтерактивном окружении выполняем один цикл событий и выходим чисто.
    browser.stepEvents();
    return 0;
  }

  // Главный цикл событий 60 FPS для X11-окна.
  while (browser.isOpen()) {
    if (!browser.stepEvents()) break;
    std::this_thread::sleep_for(std::chrono::milliseconds(16));
  }
  return 0;
}
