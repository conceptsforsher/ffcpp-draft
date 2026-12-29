/* MPL 2.0 - widget/widget
 *
 * Реализация HeadlessWindow, опционального X11Window (#ifdef FFCPP_HAS_X11)
 * и retained UI-виджетов (UiButton, UiTextInput, UiTabStrip) поверх WebRender.
 */
#include "widget/widget.hpp"

#include <algorithm>
#include <cstdlib>
#include <cstring>

#ifdef FFCPP_HAS_X11
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/keysym.h>
#endif

namespace widget {

//-----------------------------------------------------------------------------
// KeyEvent DOM mapping
//-----------------------------------------------------------------------------

std::string KeyEvent::domKey() const {
  switch (code) {
    case KeyCode::Enter: return "Enter";
    case KeyCode::Escape: return "Escape";
    case KeyCode::Backspace: return "Backspace";
    case KeyCode::Delete: return "Delete";
    case KeyCode::Tab: return "Tab";
    case KeyCode::ArrowLeft: return "ArrowLeft";
    case KeyCode::ArrowRight: return "ArrowRight";
    case KeyCode::ArrowUp: return "ArrowUp";
    case KeyCode::ArrowDown: return "ArrowDown";
    case KeyCode::Home: return "Home";
    case KeyCode::End: return "End";
    case KeyCode::PageUp: return "PageUp";
    case KeyCode::PageDown: return "PageDown";
    case KeyCode::Character: return text;
    default: return "Unidentified";
  }
}

std::string KeyEvent::domCode() const {
  switch (code) {
    case KeyCode::Enter: return "Enter";
    case KeyCode::Escape: return "Escape";
    case KeyCode::Backspace: return "Backspace";
    case KeyCode::Delete: return "Delete";
    case KeyCode::Tab: return "Tab";
    case KeyCode::ArrowLeft: return "ArrowLeft";
    case KeyCode::ArrowRight: return "ArrowRight";
    case KeyCode::ArrowUp: return "ArrowUp";
    case KeyCode::ArrowDown: return "ArrowDown";
    case KeyCode::Home: return "Home";
    case KeyCode::End: return "End";
    case KeyCode::PageUp: return "PageUp";
    case KeyCode::PageDown: return "PageDown";
    case KeyCode::Character:
      if (text.size() == 1 && std::isalpha(static_cast<unsigned char>(text[0]))) {
        return std::string("Key") +
               static_cast<char>(std::toupper(static_cast<unsigned char>(text[0])));
      }
      if (text.size() == 1 && std::isdigit(static_cast<unsigned char>(text[0]))) {
        return std::string("Digit") + text[0];
      }
      return "Space";
    default:
      return "";
  }
}

//-----------------------------------------------------------------------------
// HeadlessWindow
//-----------------------------------------------------------------------------

bool HeadlessWindow::open(int width, int height, std::string_view title) {
  mWidth = std::max(1, width);
  mHeight = std::max(1, height);
  mTitle.assign(title);
  mLastFb.resize(mWidth, mHeight);
  mOpen = true;
  return true;
}

void HeadlessWindow::close() { mOpen = false; }

void HeadlessWindow::present(const webrender::swgl::Framebuffer& fb) {
  mLastFb = fb;
  ++mPresentedFrames;
}

bool HeadlessWindow::pollEvents(
    const std::function<void(const MouseEvent&)>& onMouse,
    const std::function<void(const KeyEvent&)>& onKey) {
  if (!mOpen) return false;
  auto mq = std::move(mMouseQueue);
  mMouseQueue.clear();
  for (const auto& ev : mq) {
    if (onMouse) onMouse(ev);
  }
  auto kq = std::move(mKeyQueue);
  mKeyQueue.clear();
  for (const auto& ev : kq) {
    if (onKey) onKey(ev);
  }
  return mOpen;
}

//-----------------------------------------------------------------------------
// X11Window (опционально, когда система имеет X11 и запущен DISPLAY)
//-----------------------------------------------------------------------------

#ifdef FFCPP_HAS_X11
class X11Window : public PlatformWindow {
 public:
  ~X11Window() override { close(); }

  bool open(int width, int height, std::string_view title) override {
    mDisplay = XOpenDisplay(nullptr);
    if (!mDisplay) return false;
    int screen = DefaultScreen(mDisplay);
    mWidth = std::max(1, width);
    mHeight = std::max(1, height);
    mWindow = XCreateSimpleWindow(
        mDisplay, RootWindow(mDisplay, screen), 0, 0,
        static_cast<unsigned int>(mWidth), static_cast<unsigned int>(mHeight),
        0, BlackPixel(mDisplay, screen), WhitePixel(mDisplay, screen));
    XSelectInput(mDisplay, mWindow,
                 ExposureMask | KeyPressMask | ButtonPressMask |
                     ButtonReleaseMask | PointerMotionMask |
                     StructureNotifyMask);
    mWmDelete = XInternAtom(mDisplay, "WM_DELETE_WINDOW", False);
    XSetWMProtocols(mDisplay, mWindow, &mWmDelete, 1);
    setTitle(title);
    XMapWindow(mDisplay, mWindow);
    mGc = XCreateGC(mDisplay, mWindow, 0, nullptr);
    XFlush(mDisplay);
    mOpen = true;
    return true;
  }

  void close() override {
    if (mDisplay) {
      if (mGc) { XFreeGC(mDisplay, mGc); mGc = nullptr; }
      if (mWindow) { XDestroyWindow(mDisplay, mWindow); mWindow = 0; }
      XCloseDisplay(mDisplay);
      mDisplay = nullptr;
    }
    mOpen = false;
  }

  bool isOpen() const noexcept override { return mOpen; }
  int width() const noexcept override { return mWidth; }
  int height() const noexcept override { return mHeight; }

  void setTitle(std::string_view title) override {
    if (mDisplay && mWindow) {
      std::string s(title);
      XStoreName(mDisplay, mWindow, s.c_str());
    }
  }

  void present(const webrender::swgl::Framebuffer& fb) override {
    if (!mDisplay || !mWindow || !mGc) return;
    int w = fb.width();
    int h = fb.height();
    // Конвертируем RGBA -> BGRA для X11 ZPixmap (24/32 бит)
    size_t n = static_cast<size_t>(w) * static_cast<size_t>(h);
    char* bgra = static_cast<char*>(std::malloc(n * 4));
    if (!bgra) return;
    const uint8_t* src = fb.data();
    for (size_t i = 0; i < n; ++i) {
      bgra[i * 4 + 0] = static_cast<char>(src[i * 4 + 2]);
      bgra[i * 4 + 1] = static_cast<char>(src[i * 4 + 1]);
      bgra[i * 4 + 2] = static_cast<char>(src[i * 4 + 0]);
      bgra[i * 4 + 3] = static_cast<char>(src[i * 4 + 3]);
    }
    int screen = DefaultScreen(mDisplay);
    XImage* img = XCreateImage(mDisplay, DefaultVisual(mDisplay, screen),
                               static_cast<unsigned int>(DefaultDepth(mDisplay, screen)),
                               ZPixmap, 0, bgra,
                               static_cast<unsigned int>(w),
                               static_cast<unsigned int>(h), 32, 0);
    if (img) {
      XPutImage(mDisplay, mWindow, mGc, img, 0, 0, 0, 0,
                static_cast<unsigned int>(w), static_cast<unsigned int>(h));
      XFlush(mDisplay);
      XDestroyImage(img);  // Автоматически освобождает bgra
    } else {
      std::free(bgra);
    }
  }

  bool pollEvents(const std::function<void(const MouseEvent&)>& onMouse,
                  const std::function<void(const KeyEvent&)>& onKey) override {
    if (!mDisplay || !mOpen) return false;
    while (XPending(mDisplay) > 0) {
      XEvent ev{};
      XNextEvent(mDisplay, &ev);
      if (ev.type == ClientMessage &&
          static_cast<Atom>(ev.xclient.data.l[0]) == mWmDelete) {
        mOpen = false;
        return false;
      } else if (ev.type == ConfigureNotify) {
        mWidth = std::max(1, ev.xconfigure.width);
        mHeight = std::max(1, ev.xconfigure.height);
      } else if (ev.type == MotionNotify && onMouse) {
        onMouse({MouseEventKind::Move, static_cast<float>(ev.xmotion.x),
                 static_cast<float>(ev.xmotion.y), 0, 0, 0});
      } else if ((ev.type == ButtonPress || ev.type == ButtonRelease) && onMouse) {
        if (ev.xbutton.button == 4 || ev.xbutton.button == 5) {
          if (ev.type == ButtonPress) {
            onMouse({MouseEventKind::Wheel, static_cast<float>(ev.xbutton.x),
                     static_cast<float>(ev.xbutton.y), 0, 0,
                     ev.xbutton.button == 4 ? -48.0f : 48.0f});
          }
        } else {
          onMouse({ev.type == ButtonPress ? MouseEventKind::Down : MouseEventKind::Up,
                   static_cast<float>(ev.xbutton.x),
                   static_cast<float>(ev.xbutton.y),
                   static_cast<int>(ev.xbutton.button) - 1, 0, 0});
        }
      } else if (ev.type == KeyPress && onKey) {
        char buf[16] = {};
        KeySym sym = NoSymbol;
        int len = XLookupString(&ev.xkey, buf, sizeof(buf) - 1, &sym, nullptr);
        KeyEvent ke;
        ke.ctrl = (ev.xkey.state & ControlMask) != 0;
        ke.shift = (ev.xkey.state & ShiftMask) != 0;
        ke.alt = (ev.xkey.state & Mod1Mask) != 0;
        if (sym == XK_Return || sym == XK_KP_Enter) ke.code = KeyCode::Enter;
        else if (sym == XK_Escape) ke.code = KeyCode::Escape;
        else if (sym == XK_BackSpace) ke.code = KeyCode::Backspace;
        else if (sym == XK_Delete) ke.code = KeyCode::Delete;
        else if (sym == XK_Left) ke.code = KeyCode::ArrowLeft;
        else if (sym == XK_Right) ke.code = KeyCode::ArrowRight;
        else if (sym == XK_Up) ke.code = KeyCode::ArrowUp;
        else if (sym == XK_Down) ke.code = KeyCode::ArrowDown;
        else if (sym == XK_Home) ke.code = KeyCode::Home;
        else if (sym == XK_End) ke.code = KeyCode::End;
        else if (len > 0) {
          ke.code = KeyCode::Character;
          ke.text.assign(buf, static_cast<size_t>(len));
        }
        onKey(ke);
      }
    }
    return mOpen;
  }

 private:
  Display* mDisplay{nullptr};
  Window mWindow{0};
  GC mGc{nullptr};
  Atom mWmDelete{0};
  int mWidth{1280};
  int mHeight{720};
  bool mOpen{false};
};
#endif

std::unique_ptr<PlatformWindow> CreatePlatformWindow(bool preferHeadless) {
#ifdef FFCPP_HAS_X11
  if (!preferHeadless && std::getenv("DISPLAY") != nullptr) {
    return std::make_unique<X11Window>();
  }
#else
  (void)preferHeadless;
#endif
  return std::make_unique<HeadlessWindow>();
}

//-----------------------------------------------------------------------------
// Retained UI-виджеты (UiButton, UiTextInput, UiTabStrip)
//-----------------------------------------------------------------------------

void UiButton::paint(webrender::DisplayListBuilder& dl) const {
  if (!visible) return;
  auto bg = hovered && enabled ? bgHover : bgNormal;
  if (!enabled) bg.a *= 0.5f;
  dl.pushRect(bounds, bg, webrender::BorderRadius::uniform(4.0f));
  float fontSize = 13.0f;
  auto sz = webrender::swgl::MeasureText(label, fontSize);
  float tx = bounds.x + std::max(4.0f, (bounds.width - sz.width) * 0.5f);
  float ty = bounds.y + std::max(2.0f, (bounds.height - sz.height) * 0.5f);
  auto fg = fgColor;
  if (!enabled) fg.a *= 0.5f;
  dl.pushText({tx, ty}, label, fontSize, fg);
}

bool UiButton::handleMouse(const MouseEvent& ev) {
  if (!visible || !enabled) return false;
  bool inside = bounds.contains(ev.x, ev.y);
  if (ev.kind == MouseEventKind::Move) {
    hovered = inside;
    return false;
  }
  if (ev.kind == MouseEventKind::Up && inside && ev.button == 0) {
    if (onClick) onClick();
    return true;
  }
  return inside && ev.kind == MouseEventKind::Down;
}

void UiTextInput::setText(std::string_view s) {
  text.assign(s);
  cursorPos = text.size();
}

void UiTextInput::paint(webrender::DisplayListBuilder& dl) const {
  if (!visible) return;
  dl.pushRect(bounds, webrender::ColorF::fromU8(28, 27, 34),
              webrender::BorderRadius::uniform(6.0f));
  webrender::BorderItem bd;
  bd.bounds = bounds;
  bd.radius = webrender::BorderRadius::uniform(6.0f);
  auto col = focused ? webrender::ColorF::fromU8(0, 144, 237)
                     : webrender::ColorF::fromU8(82, 82, 94);
  bd.top = bd.right = bd.bottom = bd.left = {
      focused ? 2.0f : 1.0f, webrender::BorderStyle::Solid, col};
  dl.pushBorder(bd);

  dl.pushClip({bounds.x + 6.0f, bounds.y + 2.0f,
               std::max(1.0f, bounds.width - 12.0f),
               std::max(1.0f, bounds.height - 4.0f)});
  const std::string& shown = text.empty() ? placeholder : text;
  auto textCol = text.empty() ? webrender::ColorF::fromU8(150, 150, 165)
                              : webrender::ColorF::white();
  float ty = bounds.y + (bounds.height - 15.0f) * 0.5f;
  dl.pushText({bounds.x + 10.0f, ty}, shown, 13.0f, textCol);

  if (focused) {
    auto preSz = webrender::swgl::MeasureText(
        std::string_view(text).substr(0, std::min(cursorPos, text.size())), 13.0f);
    dl.pushRect({bounds.x + 10.0f + preSz.width, bounds.y + 5.0f, 1.5f,
                 std::max(8.0f, bounds.height - 10.0f)},
                webrender::ColorF::fromU8(0, 200, 255));
  }
  dl.popClip();
}

bool UiTextInput::handleMouse(const MouseEvent& ev) {
  if (!visible) return false;
  bool inside = bounds.contains(ev.x, ev.y);
  if (ev.kind == MouseEventKind::Down) {
    focused = inside;
    if (inside) cursorPos = text.size();
    return inside;
  }
  return false;
}

bool UiTextInput::handleKey(const KeyEvent& ev) {
  if (!focused || !ev.pressed) return false;
  if (ev.code == KeyCode::Enter) {
    if (onSubmit) onSubmit(text);
    return true;
  }
  if (ev.code == KeyCode::Backspace) {
    if (cursorPos > 0 && cursorPos <= text.size()) {
      text.erase(cursorPos - 1, 1);
      --cursorPos;
      if (onChange) onChange(text);
    }
    return true;
  }
  if (ev.code == KeyCode::Delete) {
    if (cursorPos < text.size()) {
      text.erase(cursorPos, 1);
      if (onChange) onChange(text);
    }
    return true;
  }
  if (ev.code == KeyCode::ArrowLeft) {
    if (cursorPos > 0) --cursorPos;
    return true;
  }
  if (ev.code == KeyCode::ArrowRight) {
    if (cursorPos < text.size()) ++cursorPos;
    return true;
  }
  if (ev.code == KeyCode::Home) {
    cursorPos = 0;
    return true;
  }
  if (ev.code == KeyCode::End) {
    cursorPos = text.size();
    return true;
  }
  if (ev.code == KeyCode::Character && !ev.text.empty()) {
    if (ev.ctrl && (ev.text == "a" || ev.text == "A")) {
      cursorPos = text.size();
      return true;
    }
    cursorPos = std::min(cursorPos, text.size());
    text.insert(cursorPos, ev.text);
    cursorPos += ev.text.size();
    if (onChange) onChange(text);
    return true;
  }
  return false;
}

void UiTabStrip::paint(webrender::DisplayListBuilder& dl) const {
  if (!visible) return;
  dl.pushRect(bounds, webrender::ColorF::fromU8(28, 27, 34));
  float x = bounds.x + 6.0f;
  float tabW = std::min(200.0f, std::max(80.0f, (bounds.width - 48.0f) /
                                                    std::max<size_t>(1, tabs.size())));
  static const webrender::ColorF kContainerColors[4] = {
      webrender::ColorF::fromU8(55, 173, 255),   // Personal (синий)
      webrender::ColorF::fromU8(255, 159, 0),    // Work (оранжевый)
      webrender::ColorF::fromU8(81, 205, 0),     // Banking (зелёный)
      webrender::ColorF::fromU8(255, 74, 217),   // Shopping (розовый)
  };
  for (const auto& t : tabs) {
    auto bg = t.isPrivate
                  ? (t.active ? webrender::ColorF::fromU8(116, 48, 178)
                              : webrender::ColorF::fromU8(74, 34, 114))
                  : (t.active ? webrender::ColorF::fromU8(66, 65, 77)
                              : webrender::ColorF::fromU8(38, 37, 46));
    webrender::LayoutRect tr{x, bounds.y + 4.0f, tabW - 4.0f, bounds.height - 6.0f};
    dl.pushRect(tr, bg, {6.0f, 6.0f, 0.0f, 0.0f});
    if (t.containerId > 0) {
      auto accent = kContainerColors[(t.containerId - 1) % 4];
      dl.pushRect({tr.x + 4.0f, tr.y, std::max(1.0f, tr.width - 8.0f), 3.0f}, accent);
    }
    std::string label = t.title.empty() ? "New Tab" : t.title;
    if (t.isPrivate) label = "[P] " + label;
    dl.pushClip({tr.x + 6.0f, tr.y, std::max(1.0f, tr.width - 28.0f), tr.height});
    dl.pushText({tr.x + 8.0f, tr.y + 7.0f}, label, 12.0f,
                webrender::ColorF::white());
    dl.popClip();
    // Кнопка закрытия 'x'
    dl.pushText({tr.right() - 16.0f, tr.y + 7.0f}, "x", 11.0f,
                webrender::ColorF::fromU8(180, 180, 195));
    x += tabW;
  }
  // Кнопка новой вкладки '+'
  webrender::LayoutRect plusRect{x + 4.0f, bounds.y + 5.0f, 26.0f, bounds.height - 10.0f};
  dl.pushRect(plusRect, webrender::ColorF::fromU8(56, 56, 64),
              webrender::BorderRadius::uniform(4.0f));
  dl.pushText({plusRect.x + 9.0f, plusRect.y + 4.0f}, "+", 14.0f,
              webrender::ColorF::white());
}

bool UiTabStrip::handleMouse(const MouseEvent& ev) {
  if (!visible || ev.kind != MouseEventKind::Up || !bounds.contains(ev.x, ev.y)) {
    return false;
  }
  float x = bounds.x + 6.0f;
  float tabW = std::min(200.0f, std::max(80.0f, (bounds.width - 48.0f) /
                                                    std::max<size_t>(1, tabs.size())));
  for (const auto& t : tabs) {
    webrender::LayoutRect tr{x, bounds.y + 4.0f, tabW - 4.0f, bounds.height - 6.0f};
    if (tr.contains(ev.x, ev.y)) {
      if (ev.x >= tr.right() - 22.0f) {
        if (onCloseTab) onCloseTab(t.id);
      } else {
        if (onSelectTab) onSelectTab(t.id);
      }
      return true;
    }
    x += tabW;
  }
  webrender::LayoutRect plusRect{x + 4.0f, bounds.y + 5.0f, 26.0f, bounds.height - 10.0f};
  if (plusRect.contains(ev.x, ev.y)) {
    if (onNewTab) onNewTab();
    return true;
  }
  return false;
}

}  // namespace widget
