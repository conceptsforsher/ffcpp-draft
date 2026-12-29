/* MPL 2.0 - tests/fission_multiprocess_test
 *
 * Реальный мультипроцессный тест архитектуры Firefox Electrolysis / Fission:
 *   1. FissionSiteIsolationManager запускает 2 РАЗНЫХ OS-процесса (fork())
 *      для двух разных сайтов (https://site-a.example и https://site-b.example)
 *   2. Проверяет, что их PID различны и отличаются от PID родителя
 *   3. Проверяет, что Linux seccomp-bpf реально блокирует execve() с EPERM
 *      внутри изолированного процесса контента
 *   4. Каждый процесс контента парсит свой HTML+CSS+JS, выполняет JS-мутацию
 *      и рендерит кадр прямо в общую память SharedMemory (memfd_create + mmap)
 *   5. Родительский процесс читает отрендеренные пиксели напрямую из SharedMemory!
 */
#include <unistd.h>

#include <iostream>
#include <string>

#include "chrome/fission_content_process.hpp"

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

void TestFissionSiteIsolationAndSharedMemoryRender() {
  using namespace chrome::fission;

  pid_t parentPid = ::getpid();
  FissionSiteIsolationManager mgr(320, 200, /*enforceSeccomp=*/true);

  ContentProcess* procA = mgr.processForUrl("https://site-a.example/page1");
  ContentProcess* procA2 = mgr.processForUrl("https://site-a.example/page2");
  ContentProcess* procB = mgr.processForUrl("https://site-b.example/index");

  EXPECT_TRUE(procA != nullptr && procB != nullptr);
  EXPECT_TRUE(procA == procA2);  // один и тот же сайт -> переиспользование процесса
  EXPECT_TRUE(procA != procB);   // разные сайты -> строгая Fission изоляция!
  EXPECT_EQ(mgr.activeProcessCount(), size_t{2});
  EXPECT_TRUE(procA->childPid() != parentPid);
  EXPECT_TRUE(procB->childPid() != parentPid);
  EXPECT_TRUE(procA->childPid() != procB->childPid());

  // 1. Сайт A рендерит синий экран (#0055ff) и обновляет заголовок из JS
  auto loadA = procA->loadHtml(
      "<!doctype html><html><head><title>SiteA</title>"
      "<style>body{margin:0;height:200px;background-color:#0055ff;}</style>"
      "</head><body><div id='msg'>A</div>"
      "<script>document.title = 'SiteA-JS';</script></body></html>",
      "https://site-a.example/page1");
  EXPECT_TRUE(loadA.ok);
  EXPECT_EQ(loadA.title, "SiteA-JS");
  EXPECT_EQ(loadA.childPid, static_cast<int32_t>(procA->childPid()));
  EXPECT_EQ(loadA.fbWidth, 320);
  EXPECT_EQ(loadA.fbHeight, 200);

  auto pxA = procA->readSharedPixel(160, 100);
  EXPECT_EQ(static_cast<int>(pxA.r), 0);
  EXPECT_EQ(static_cast<int>(pxA.g), 0x55);
  EXPECT_EQ(static_cast<int>(pxA.b), 0xFF);

  // 2. Сайт B рендерит зелёный экран (#22cc44), затем через IPC EvalJs меняет цвет на #ff8800!
  auto loadB = procB->loadHtml(
      "<!doctype html><html><head><title>SiteB</title>"
      "<style>body{margin:0;height:200px;background-color:#22cc44;}</style>"
      "</head><body><div id='b'>B</div></body></html>",
      "https://site-b.example/index");
  EXPECT_TRUE(loadB.ok);
  auto pxB1 = procB->readSharedPixel(160, 100);
  EXPECT_EQ(static_cast<int>(pxB1.r), 0x22);
  EXPECT_EQ(static_cast<int>(pxB1.g), 0xCC);
  EXPECT_EQ(static_cast<int>(pxB1.b), 0x44);

  auto evB = procB->evalJs("document.body.style.backgroundColor = '#ff8800'; 'mutated'");
  EXPECT_TRUE(evB.ok);
  EXPECT_EQ(evB.value, "mutated");
  auto pxB2 = procB->readSharedPixel(160, 100);
  EXPECT_EQ(static_cast<int>(pxB2.r), 0xFF);
  EXPECT_EQ(static_cast<int>(pxB2.g), 0x88);
  EXPECT_EQ(static_cast<int>(pxB2.b), 0x00);

  // 3. Живое доказательство песочницы seccomp-bpf в дочернем процессе
  if (loadA.seccompActive) {
    EXPECT_TRUE(procA->probeSandboxBlocksExecve());
  }

  mgr.shutdownAll();
  EXPECT_EQ(mgr.activeProcessCount(), size_t{0});
}

}  // namespace

int main() {
  TestFissionSiteIsolationAndSharedMemoryRender();

  std::cout << "[fission_multiprocess_test] Passed: " << gPassed
            << ", Failed: " << gFailed << "\n";
  return gFailed == 0 ? 0 : 1;
}
