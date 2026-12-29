/* MPL 2.0 - tests/compositor_ipc_widget_test.cpp
 *
 * Интеграционные тесты композитора (APZ/VSync/Swapchain), реального Linux IPC
 * (fork + AF_UNIX + SCM_RIGHTS + SharedMemory + ActorRouter + seccomp-bpf)
 * и оконного слоя Widget (HeadlessWindow + UiButton/UiTextInput/UiTabStrip).
 */
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <cmath>
#include <cstring>
#include <iostream>
#include <string>

#include "compositor/compositor.hpp"
#include "dom/html_parser.hpp"
#include "ipc/ipc.hpp"
#include "layout/layout_engine.hpp"
#include "style/stylist.hpp"
#include "widget/widget.hpp"

namespace {

int gPassed = 0;
int gFailed = 0;

#define EXPECT_TRUE(cond)                                                     \
  do {                                                                        \
    if (cond) {                                                               \
      ++gPassed;                                                              \
    } else {                                                                  \
      ++gFailed;                                                              \
      std::cerr << "FAIL [" << __func__ << ":" << __LINE__ << "]: " #cond     \
                << "\n";                                                      \
    }                                                                         \
  } while (0)

#define EXPECT_EQ(a, b)                                                       \
  do {                                                                        \
    auto _a = (a);                                                            \
    auto _b = (b);                                                            \
    if (_a == _b) {                                                           \
      ++gPassed;                                                              \
    } else {                                                                  \
      ++gFailed;                                                              \
      std::cerr << "FAIL [" << __func__ << ":" << __LINE__ << "]: " #a        \
                << " != " #b << " (" << _a << " vs " << _b << ")\n";          \
    }                                                                         \
  } while (0)

// 1. Композитор APZ (прокрутка, инерция fling, pinch-zoom, VSync, Swapchain)
void TestCompositorAndApz() {
  compositor::ApzController apz;
  apz.setMetrics({400.0f, 300.0f, 400.0f, 1500.0f, 0.5f, 4.0f});
  apz.scrollBy(0.0f, 100.0f);
  EXPECT_TRUE(std::fabs(apz.scrollOffset().y - 100.0f) < 0.1f);

  // Fling-инерция должна плавно сдвигать и затухать
  apz.startFling(0.0f, 800.0f);
  EXPECT_TRUE(apz.isAnimating());
  for (int i = 0; i < 120; ++i) apz.advanceAnimation(1.0f / 60.0f);
  EXPECT_TRUE(apz.scrollOffset().y > 200.0f);
  EXPECT_TRUE(!apz.isAnimating());

  // ZoomAt увеличивает зум и ограничивается maxZoom
  apz.zoomAt(200.0f, 150.0f, 2.0f);
  EXPECT_TRUE(std::fabs(apz.zoom() - 2.0f) < 0.01f);
  apz.zoomAt(200.0f, 150.0f, 10.0f);
  EXPECT_TRUE(std::fabs(apz.zoom() - 4.0f) < 0.01f);

  // VSync и DamageTracker
  compositor::VsyncScheduler vsync(60.0);
  EXPECT_EQ(vsync.tick(0.0), 1u);
  EXPECT_EQ(vsync.tick(5.0), 1u);
  EXPECT_EQ(vsync.tick(17.0), 2u);

  compositor::DamageTracker dmg;
  dmg.invalidate({10, 20, 30, 40});
  dmg.invalidate({50, 10, 20, 80});
  auto bb = dmg.boundingDamage();
  EXPECT_TRUE(std::fabs(bb.x - 10.0f) < 0.1f && std::fabs(bb.y - 10.0f) < 0.1f);
  EXPECT_TRUE(std::fabs(bb.right() - 70.0f) < 0.1f && std::fabs(bb.bottom() - 90.0f) < 0.1f);

  // CompositorBridge поверх реального HTML + Layout + Scroll!
  const std::string html = R"(<!doctype html><html><head><style>
    body { margin: 0; }
    #top { height: 200px; background-color: #ff0000; }
    #bot { height: 200px; background-color: #00ff00; }
  </style></head><body><div id="top"></div><div id="bot"></div></body></html>)";
  auto doc = dom::ParseHtmlDocument(html);
  style::Stylist stylist;
  doc->computeStyles(stylist);
  layout::PresShell shell;
  shell.reflow(*doc, 200.0f, 150.0f);

  compositor::CompositorBridge bridge(200, 150);
  bridge.compositeFrame(shell);
  // Без прокрутки в (50, 50) красный #top
  EXPECT_EQ(static_cast<int>(bridge.frontBuffer().getPixel(50, 50).r), 255);
  EXPECT_EQ(static_cast<int>(bridge.frontBuffer().getPixel(50, 50).g), 0);

  // Прокручиваем на 220px вниз -> в (50, 50) теперь зелёный #bot!
  bridge.apz().scrollTo(0.0f, 220.0f);
  bridge.compositeFrame(shell);
  EXPECT_EQ(static_cast<int>(bridge.frontBuffer().getPixel(50, 50).r), 0);
  EXPECT_EQ(static_cast<int>(bridge.frontBuffer().getPixel(50, 50).g), 255);
}

// 2. Реальный межпроцессный IPC: Pickle + fork() + SCM_RIGHTS + SharedMemory + seccomp-bpf!
void TestRealMultiprocessIpcAndSandbox() {
  // Проверка кодека Pickle
  ipc::PickleWriter pw;
  pw.writeBool(true);
  pw.writeInt32(-42);
  pw.writeUint64(0x123456789ABCDEF0ULL);
  pw.writeDouble(3.14159);
  pw.writeString("PBrowser::LoadURI");
  auto raw = pw.take();

  ipc::PickleReader pr(raw);
  bool b = false;
  int32_t i32 = 0;
  uint64_t u64 = 0;
  double dbl = 0.0;
  std::string str;
  EXPECT_TRUE(pr.readBool(b) && b);
  EXPECT_TRUE(pr.readInt32(i32) && i32 == -42);
  EXPECT_TRUE(pr.readUint64(u64) && u64 == 0x123456789ABCDEF0ULL);
  EXPECT_TRUE(pr.readDouble(dbl) && std::fabs(dbl - 3.14159) < 1e-9);
  EXPECT_TRUE(pr.readString(str) && str == "PBrowser::LoadURI");

  // Генератор seccomp-bpf для всех профилей
  auto contentBpf = ipc::BuildSeccompFilter(ipc::SandboxProfile::Content);
  auto gpuBpf = ipc::BuildSeccompFilter(ipc::SandboxProfile::Gpu);
  EXPECT_TRUE(contentBpf.size() >= 6);
  EXPECT_TRUE(gpuBpf.size() >= 4);

  // Реальный fork() Content-процесса с передачей SharedMemory FD по SCM_RIGHTS
  // и проверкой активации seccomp-bpf в дочернем процессе!
  auto [parentCh, childCh] = ipc::UnixSocketChannel::createPair();
  EXPECT_TRUE(parentCh.valid() && childCh.valid());

  auto shm = ipc::SharedMemory::create(4096, "ffcpp-frame");
  EXPECT_TRUE(shm.valid());
  std::memcpy(shm.data(), "HELLO_SHARED_FRAMEBUFFER", 25);

  pid_t pid = ::fork();
  EXPECT_TRUE(pid >= 0);

  if (pid == 0) {
    // Дочерний процесс контента
    parentCh.close();
    shm.close();

    // Применяем песочницу Linux seccomp-bpf в дочернем процессе
    auto sb = ipc::ApplyLinuxSandbox(ipc::SandboxProfile::Content, true);
    bool execveBlocked = false;
    if (sb.seccompApplied) {
      char* const argv[] = {const_cast<char*>("/bin/true"), nullptr};
      int r = ::execve("/bin/true", argv, nullptr);
      execveBlocked = (r == -1 && errno == EPERM);
    } else {
      execveBlocked = sb.noNewPrivsApplied;
    }

    auto req = childCh.recv(5000);
    if (!req || req->attachedFds.size() != 1) _exit(2);

    int rxFd = req->attachedFds[0];
    auto childShm = ipc::SharedMemory::attachFd(rxFd, 4096);
    if (!childShm.valid()) _exit(3);

    bool matched = (std::memcmp(childShm.data(), "HELLO_SHARED_FRAMEBUFFER", 25) == 0);
    std::memcpy(childShm.data() + 64, "RENDERED_BY_CONTENT", 20);

    ipc::PickleWriter replyPw;
    replyPw.writeBool(matched);
    replyPw.writeBool(execveBlocked);
    ipc::IpcMessage reply{ipc::ProtocolId::PContent, 2, req->routingId,
                          replyPw.take(), {}};
    childCh.send(reply);
    _exit(0);
  }

  // Родительский процесс браузера
  childCh.close();
  ipc::PickleWriter reqPw;
  reqPw.writeUint32(4096);
  ipc::IpcMessage req{ipc::ProtocolId::PContent, 1, 77, reqPw.take(), {shm.fd()}};
  EXPECT_TRUE(parentCh.send(req));

  auto reply = parentCh.recv(5000);
  EXPECT_TRUE(reply.has_value());
  if (reply) {
    EXPECT_EQ(reply->routingId, 77u);
    ipc::PickleReader rdr(reply->payload);
    bool matched = false;
    bool sandboxOk = false;
    EXPECT_TRUE(rdr.readBool(matched) && matched);
    EXPECT_TRUE(rdr.readBool(sandboxOk) && sandboxOk);
  }

  int status = 0;
  ::waitpid(pid, &status, 0);
  EXPECT_TRUE(WIFEXITED(status) && WEXITSTATUS(status) == 0);
  // Родитель видит данные, записанные дочерним процессом в общую память!
  EXPECT_EQ(std::string(reinterpret_cast<const char*>(shm.data() + 64)),
            "RENDERED_BY_CONTENT");
}

// 3. Тест оконного слоя HeadlessWindow и UI-виджетов (TextInput, Button, TabStrip)
void TestWidgetAndUiToolkit() {
  widget::HeadlessWindow win;
  EXPECT_TRUE(win.open(800, 600, "Firefox C++"));
  EXPECT_EQ(win.title(), "Firefox C++");

  widget::UiTextInput urlbar;
  urlbar.bounds = {80, 40, 500, 32};
  std::string submitted;
  urlbar.onSubmit = [&](const std::string& s) { submitted = s; };

  // Клик в адресную строку + ввод текста + Backspace + Enter
  EXPECT_TRUE(urlbar.handleMouse({widget::MouseEventKind::Down, 120, 55, 0, 0, 0}));
  EXPECT_TRUE(urlbar.focused);
  for (char c : std::string("https://mozx")) {
    urlbar.handleKey({widget::KeyCode::Character, std::string(1, c), false, false, false, true});
  }
  urlbar.handleKey({widget::KeyCode::Backspace, "", false, false, false, true});
  urlbar.handleKey({widget::KeyCode::Enter, "", false, false, false, true});
  EXPECT_EQ(submitted, "https://moz");

  widget::UiButton backBtn;
  backBtn.bounds = {10, 40, 30, 32};
  backBtn.label = "<";
  bool clicked = false;
  backBtn.onClick = [&]() { clicked = true; };
  EXPECT_TRUE(backBtn.handleMouse({widget::MouseEventKind::Up, 20, 50, 0, 0, 0}));
  EXPECT_TRUE(clicked);

  widget::UiTabStrip tabs;
  tabs.bounds = {0, 0, 800, 34};
  tabs.tabs = {{1, "Tab 1", true, false}, {2, "Tab 2", false, false}};
  uint64_t selected = 0;
  tabs.onSelectTab = [&](uint64_t id) { selected = id; };
  tabs.handleMouse({widget::MouseEventKind::Up, 240, 15, 0, 0, 0});
  EXPECT_EQ(selected, 2u);

  // Рендерим UI-виджеты в WebRender и презентуем в HeadlessWindow
  webrender::DisplayListBuilder dl({0, 1}, {800, 600});
  tabs.paint(dl);
  backBtn.paint(dl);
  urlbar.paint(dl);
  webrender::Renderer r;
  webrender::swgl::Framebuffer fb(800, 600);
  r.render(dl.finalize(1), fb, webrender::ColorF::fromU8(43, 42, 51));
  win.present(fb);
  EXPECT_EQ(win.presentedFrames(), 1u);
}

}  // namespace

int main() {
  TestCompositorAndApz();
  TestRealMultiprocessIpcAndSandbox();
  TestWidgetAndUiToolkit();

  std::cout << "[compositor_ipc_widget_test] Passed: " << gPassed
            << ", Failed: " << gFailed << "\n";
  return gFailed == 0 ? 0 : 1;
}
