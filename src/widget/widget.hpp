/* MPL 2.0 - widget/widget
 *
 * Платформенный слой окон (Headless + X11) и retained UI-тулкит для Firefox Chrome
 * (архитектурный аналог widget/nsIWidget.h, widget/gtk/ и widget/headless/):
 *   - события мыши, клавиатуры (DOM key/code), колеса прокрутки и изменения размера
 *   - HeadlessWindow и X11Window (под #ifdef FFCPP_HAS_X11)
 *   - UI-виджеты (UiButton, UiTextInput с курсором и выделением, UiTabStrip),
 *     рендерящиеся напрямую через webrender::DisplayListBuilder
 */
#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "webrender/renderer.hpp"
#include "webrender/swgl.hpp"
#include "webrender/webrender_api.hpp"

namespace widget {

//-----------------------------------------------------------------------------
// События ввода и карта клавиш (DOM KeyboardEvent)
//-----------------------------------------------------------------------------

enum class KeyCode : uint16_t {
  Unknown = 0,
  Enter,
  Escape,
  Backspace,
  Delete,
  Tab,
  ArrowLeft,
  ArrowRight,
  ArrowUp,
  ArrowDown,
  Home,
  End,
  PageUp,
  PageDown,
  Character,
};

struct KeyEvent {
  KeyCode code{KeyCode::Unknown};
  std::string text;   // UTF-8 символ для Character
  bool ctrl{false};
  bool shift{false};
  bool alt{false};
  bool pressed{true};

  std::string domKey() const;
  std::string domCode() const;
};

enum class MouseEventKind : uint8_t {
  Move = 0,
  Down,
  Up,
  Wheel,
};

struct MouseEvent {
  MouseEventKind kind{MouseEventKind::Move};
  float x{0.0f};
  float y{0.0f};
  int button{0};  // 0=Left, 1=Middle, 2=Right
  float wheelDeltaX{0.0f};
  float wheelDeltaY{0.0f};
};

//-----------------------------------------------------------------------------
// Платформенное окно (HeadlessWindow + X11Window)
//-----------------------------------------------------------------------------

class PlatformWindow {
 public:
  virtual ~PlatformWindow() = default;
  virtual bool open(int width, int height, std::string_view title) = 0;
  virtual void close() = 0;
  virtual bool isOpen() const noexcept = 0;
  virtual int width() const noexcept = 0;
  virtual int height() const noexcept = 0;
  virtual void setTitle(std::string_view title) = 0;
  virtual void present(const webrender::swgl::Framebuffer& fb) = 0;
  virtual bool pollEvents(const std::function<void(const MouseEvent&)>& onMouse,
                          const std::function<void(const KeyEvent&)>& onKey) = 0;
};

class HeadlessWindow : public PlatformWindow {
 public:
  bool open(int width, int height, std::string_view title) override;
  void close() override;
  bool isOpen() const noexcept override { return mOpen; }
  int width() const noexcept override { return mWidth; }
  int height() const noexcept override { return mHeight; }
  void setTitle(std::string_view title) override { mTitle.assign(title); }
  const std::string& title() const noexcept { return mTitle; }
  void present(const webrender::swgl::Framebuffer& fb) override;
  bool pollEvents(const std::function<void(const MouseEvent&)>& onMouse,
                  const std::function<void(const KeyEvent&)>& onKey) override;

  // Инъекция синтетических событий (для headless-автоматизации и тестов).
  void injectMouse(const MouseEvent& ev) { mMouseQueue.push_back(ev); }
  void injectKey(const KeyEvent& ev) { mKeyQueue.push_back(ev); }
  const webrender::swgl::Framebuffer& lastPresented() const noexcept { return mLastFb; }
  uint64_t presentedFrames() const noexcept { return mPresentedFrames; }

 private:
  bool mOpen{false};
  int mWidth{1280};
  int mHeight{720};
  std::string mTitle;
  webrender::swgl::Framebuffer mLastFb;
  uint64_t mPresentedFrames{0};
  std::vector<MouseEvent> mMouseQueue;
  std::vector<KeyEvent> mKeyQueue;
};

// Фабрика окна: создаёт X11Window, если доступен DISPLAY и FFCPP_HAS_X11,
// иначе автоматически откатывается к HeadlessWindow.
std::unique_ptr<PlatformWindow> CreatePlatformWindow(bool preferHeadless = false);

//-----------------------------------------------------------------------------
// Retained UI-тулкит поверх WebRender (для Firefox Chrome: вкладки, URL-бар, кнопки)
//-----------------------------------------------------------------------------

class UiWidget {
 public:
  virtual ~UiWidget() = default;

  webrender::LayoutRect bounds{};
  bool visible{true};
  bool hovered{false};
  bool focused{false};

  virtual void paint(webrender::DisplayListBuilder& dl) const = 0;
  virtual bool handleMouse(const MouseEvent& ev) { (void)ev; return false; }
  virtual bool handleKey(const KeyEvent& ev) { (void)ev; return false; }
};

class UiButton : public UiWidget {
 public:
  std::string label;
  bool enabled{true};
  webrender::ColorF bgNormal{webrender::ColorF::fromU8(56, 56, 61)};
  webrender::ColorF bgHover{webrender::ColorF::fromU8(82, 82, 94)};
  webrender::ColorF fgColor{webrender::ColorF::white()};
  std::function<void()> onClick;

  void paint(webrender::DisplayListBuilder& dl) const override;
  bool handleMouse(const MouseEvent& ev) override;
};

class UiTextInput : public UiWidget {
 public:
  std::string text;
  std::string placeholder;
  size_t cursorPos{0};
  std::function<void(const std::string&)> onSubmit;
  std::function<void(const std::string&)> onChange;

  void setText(std::string_view s);
  void paint(webrender::DisplayListBuilder& dl) const override;
  bool handleMouse(const MouseEvent& ev) override;
  bool handleKey(const KeyEvent& ev) override;
};

struct TabVisualItem {
  uint64_t id{0};
  std::string title;
  bool active{false};
  bool loading{false};
  bool isPrivate{false};
  uint32_t containerId{0};
};

class UiTabStrip : public UiWidget {
 public:
  std::vector<TabVisualItem> tabs;
  std::function<void(uint64_t)> onSelectTab;
  std::function<void(uint64_t)> onCloseTab;
  std::function<void()> onNewTab;

  void paint(webrender::DisplayListBuilder& dl) const override;
  bool handleMouse(const MouseEvent& ev) override;
};

}  // namespace widget
