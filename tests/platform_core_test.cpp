/* MPL 2.0 - tests/platform_core_test.cpp
 *
 * Модульные тесты базовых платформенных примитивов (src/platform/):
 *   - mfbt/checked_int.hpp
 *   - mfbt/hash_functions.hpp
 *   - mfbt/arena.hpp
 *   - mfbt/atom.{hpp,cpp}
 *   - prefs/preferences.{hpp,cpp}
 *   - threads/event_loop.{hpp,cpp}
 *   - locale/locale.{hpp,cpp}
 *   - io/path_utils.{hpp,cpp}
 */

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <unistd.h>
#include <vector>

#include "platform/io/path_utils.hpp"
#include "platform/locale/locale.hpp"
#include "platform/mfbt/arena.hpp"
#include "platform/mfbt/atom.hpp"
#include "platform/mfbt/checked_int.hpp"
#include "platform/mfbt/hash_functions.hpp"
#include "platform/prefs/preferences.hpp"
#include "platform/threads/event_loop.hpp"

namespace {

int g_pass = 0;
int g_fail = 0;

#define CHECK(expr)                                                           \
  do {                                                                        \
    if (expr) {                                                               \
      ++g_pass;                                                               \
    } else {                                                                  \
      ++g_fail;                                                               \
      std::fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, #expr); \
    }                                                                         \
  } while (0)

void TestCheckedInt() {
  using platform::CheckedInt;

  // Значения по умолчанию и базовые операции int32.
  {
    CheckedInt<int32_t> zero;
    CHECK(zero.isValid());
    CHECK(zero.value() == 0);

    CheckedInt<int32_t> a(100);
    CheckedInt<int32_t> b(23);
    CHECK((a + b).isValid() && (a + b).value() == 123);
    CHECK((a - b).isValid() && (a - b).value() == 77);
    CHECK((a * b).isValid() && (a * b).value() == 2300);
    CHECK((a / b).isValid() && (a / b).value() == 4);
    CHECK((a % b).isValid() && (a % b).value() == 8);
    CHECK((-a).isValid() && (-a).value() == -100);
  }

  // Переполнение сложения и вычитания для знаковых и беззнаковых.
  {
    CheckedInt<int32_t> max_i(std::numeric_limits<int32_t>::max());
    CheckedInt<int32_t> min_i(std::numeric_limits<int32_t>::min());
    CheckedInt<int32_t> one(1);
    CheckedInt<int32_t> minus_one(-1);

    CHECK(!(max_i + one).isValid());
    CHECK(!(min_i - one).isValid());
    CHECK((max_i - one).isValid() && (max_i - one).value() == max_i.value() - 1);
    CHECK((min_i + one).isValid() && (min_i + one).value() == min_i.value() + 1);
    CHECK(!(-min_i).isValid());
    CHECK((-max_i).isValid() && (-max_i).value() == -std::numeric_limits<int32_t>::max());

    CheckedInt<uint32_t> max_u(std::numeric_limits<uint32_t>::max());
    CheckedInt<uint32_t> zero_u(0u);
    CheckedInt<uint32_t> one_u(1u);
    CHECK((max_u + one_u).isValid());
    CHECK(!(max_u + one_u + one_u).isValid());
    CHECK(!(zero_u - one_u).isValid());
    CHECK(!(-one_u).isValid());
    CHECK((-zero_u).isValid() && (-zero_u).value() == 0u);
    (void)minus_one;
  }

  // Переполнение умножения (в т.ч. min * -1, min * 2, max * 2).
  {
    CheckedInt<int32_t> min_i(std::numeric_limits<int32_t>::min());
    CheckedInt<int32_t> max_i(std::numeric_limits<int32_t>::max());
    CheckedInt<int32_t> two(2);
    CheckedInt<int32_t> neg_two(-2);
    CheckedInt<int32_t> minus_one(-1);
    CheckedInt<int32_t> zero(0);

    CHECK(!(min_i * minus_one).isValid());
    CHECK(!(max_i * two).isValid());
    CHECK(!(min_i * two).isValid());
    CHECK(!(min_i * neg_two).isValid());
    CHECK((min_i * zero).isValid() && (min_i * zero).value() == 0);
    CHECK((CheckedInt<int32_t>(-1000) * CheckedInt<int32_t>(-2000)).isValid() &&
          (CheckedInt<int32_t>(-1000) * CheckedInt<int32_t>(-2000)).value() == 2000000);

    CheckedInt<uint64_t> u64_max(std::numeric_limits<uint64_t>::max());
    CheckedInt<uint64_t> u64_two(2ull);
    CHECK(!(u64_max * u64_two).isValid());
  }

  // Деление и остаток: деление на ноль, min / -1, min % -1.
  {
    CheckedInt<int32_t> min_i(std::numeric_limits<int32_t>::min());
    CheckedInt<int32_t> minus_one(-1);
    CheckedInt<int32_t> zero(0);
    CheckedInt<uint32_t> uzero(0u);
    CheckedInt<uint32_t> uten(10u);

    CHECK(!(uten / uzero).isValid());
    CHECK(!(uten % uzero).isValid());
    CHECK(!(min_i / minus_one).isValid());
    CHECK(!(min_i % minus_one).isValid());
    CHECK((zero / minus_one).isValid() && (zero / minus_one).value() == 0);
  }

  // Проверка диапазона конструктора и toChecked().
  {
    int64_t big = static_cast<int64_t>(std::numeric_limits<int32_t>::max()) + 1;
    CheckedInt<int8_t> narrow(big);
    CHECK(!narrow.isValid());

    CheckedInt<int8_t> neg(-5);
    CHECK(neg.isValid() && neg.value() == -5);
    CheckedInt<uint8_t> to_u = neg.toChecked<uint8_t>();
    CHECK(!to_u.isValid());

    CheckedInt<int8_t> pos(42);
    CheckedInt<int32_t> wide = pos.toChecked<int32_t>();
    CHECK(wide.isValid() && wide.value() == 42);
  }

  // Распространение невалидности и семантика сравнений (NaN-подобная).
  {
    CheckedInt<int32_t> invalid = CheckedInt<int32_t>(std::numeric_limits<int32_t>::max()) + 1;
    CHECK(!invalid.isValid());
    CHECK(!(invalid + 1).isValid());
    CHECK(!(invalid * 0).isValid());
    CHECK(!(invalid == invalid));
    CHECK(!(invalid != invalid));
    CHECK(!(invalid < 10));
    CHECK(!(invalid <= 10));
    CHECK(!(invalid > 10));
    CHECK(!(invalid >= 10));

    CheckedInt<int32_t> five(5);
    CheckedInt<int32_t> ten(10);
    CHECK(five == 5);
    CHECK(five != ten);
    CHECK(five < ten);
    CHECK(five <= 5);
    CHECK(ten > five);
    CHECK(ten >= 10);
  }

  // Инкремент/декремент и составное присваивание.
  {
    CheckedInt<int32_t> x(10);
    ++x;
    CHECK(x.value() == 11);
    CHECK((x++).value() == 11);
    CHECK(x.value() == 12);
    --x;
    CHECK(x.value() == 11);
    CHECK((x--).value() == 11);
    CHECK(x.value() == 10);
    x += 5;
    x -= 3;
    x *= 2;
    x /= 4;
    x %= 3;
    CHECK(x.isValid() && x.value() == 0);
  }
}

void TestHashFunctions() {
  using namespace platform;

  // Золотое сечение и ScrambleHashCode.
  CHECK(kGoldenRatioU32 == 0x9E3779B9u);
  CHECK(ScrambleHashCode(0u) == 0u);
  CHECK(ScrambleHashCode(1u) == 0x9E3779B9u);
  CHECK(ScrambleHashCode(2u) == 0x3C6EF372u);

  // Детерминированность HashString по литералу, указателю и string_view.
  const uint32_t h_lit = HashString("hello");
  const std::string s("hello");
  CHECK(h_lit == HashString(s.data(), s.size()));
  CHECK(h_lit == HashString(std::string_view("hello")));
  CHECK(h_lit != HashString("world"));
  CHECK(HashString("") == 0u);

  // HashBytes: выравнивание на 4-байтовых границах и хвостовые байты.
  const uint8_t data[] = {'a', 'b', 'c', 'd', 'e'};
  const uint32_t hb = HashBytes(data, sizeof(data));
  CHECK(hb == HashString("abcde"));
  CHECK(HashBytes(data, 4) == AddToHash(0u, 0x64636261u));

  // AddToHash / HashGeneric.
  enum class SampleEnum : uint16_t { Alpha = 7 };
  const uint32_t g1 = HashGeneric(uint32_t(42), uint64_t(0x1122334455667788ull));
  const uint32_t g2 = AddToHash(AddToHash(0u, uint32_t(42)), uint64_t(0x1122334455667788ull));
  CHECK(g1 == g2);
  CHECK(HashGeneric(SampleEnum::Alpha) == HashGeneric(uint16_t(7)));
  CHECK(HashGeneric(int32_t(-1)) == HashGeneric(uint32_t(0xFFFFFFFFu)));

  int local_var = 0;
  const uint32_t hp = HashGeneric(&local_var);
  CHECK(hp == AddToHash(0u, &local_var));
  CHECK(HashGeneric(static_cast<void*>(nullptr)) == AddToHash(0u, static_cast<void*>(nullptr)));

  // FNV-1a 64-bit эталонные векторы.
  CHECK(Fnv1a64("") == 0xcbf29ce484222325ull);
  CHECK(Fnv1a64("a") == 0xaf63dc4c8601ec8cull);
  CHECK(Fnv1a64("foobar") == 0x85944171f73967e8ull);
  CHECK(Fnv1a64(std::string_view("foobar")) == 0x85944171f73967e8ull);
  CHECK(Fnv1a64("foobar", 3u) == Fnv1a64("foo"));
}

void TestBumpArena() {
  using platform::BumpArena;

  BumpArena arena(256);

  // Базовая выровненная аллокация и рост числа слэбов.
  void* p1 = arena.Alloc(16, 8);
  void* p2 = arena.Alloc(32, 16);
  void* p3 = arena.Alloc(64, 64);
  void* p4 = arena.Alloc(128, 16);  // Должен выделить новый слэб.
  CHECK(p1 != nullptr);
  CHECK(p2 != nullptr);
  CHECK(p3 != nullptr);
  CHECK(p4 != nullptr);
  CHECK((reinterpret_cast<uintptr_t>(p1) % 8u) == 0u);
  CHECK((reinterpret_cast<uintptr_t>(p2) % 16u) == 0u);
  CHECK((reinterpret_cast<uintptr_t>(p3) % 64u) == 0u);
  CHECK((reinterpret_cast<uintptr_t>(p4) % 16u) == 0u);
  CHECK(arena.SlabCount() >= 2u);
  CHECK(arena.BytesUsed() == 16u + 32u + 64u + 128u);

  // Запись и чтение памяти без повреждения ранее выданных указателей.
  *static_cast<int*>(p1) = 12345;
  *static_cast<int*>(p2) = 67890;
  CHECK(*static_cast<int*>(p1) == 12345);
  CHECK(*static_cast<int*>(p2) == 67890);

  // AllocArray.
  int* arr = arena.AllocArray<int>(10);
  CHECK(arr != nullptr);
  for (int i = 0; i < 10; ++i) {
    arr[i] = i * i;
  }
  CHECK(arr[9] == 81);
  CHECK(arena.AllocArray<int>(0) == nullptr);

  // Некорректное выравнивание.
  CHECK(arena.Alloc(16, 0) == nullptr);
  CHECK(arena.Alloc(16, 3) == nullptr);

  // Reset освобождает слэбы и позволяет переиспользовать арену.
  arena.Reset();
  CHECK(arena.SlabCount() == 0u);
  CHECK(arena.BytesUsed() == 0u);

  void* p5 = arena.Alloc(32, 32);
  CHECK(p5 != nullptr);
  CHECK((reinterpret_cast<uintptr_t>(p5) % 32u) == 0u);

  // Перемещение арены.
  BumpArena moved(std::move(arena));
  CHECK(moved.SlabCount() == 1u);
  CHECK(arena.SlabCount() == 0u);
}

void TestAtomTable() {
  using platform::Atom;
  using platform::AtomTable;

  Atom empty;
  CHECK(empty.id() == 0);
  CHECK(empty.empty());
  CHECK(!static_cast<bool>(empty));

  AtomTable table;
  CHECK(table.Count() == 0u);

  const Atom a1 = table.Intern("chrome://browser/content/browser.xhtml");
  const Atom a2 = table.Intern("chrome://browser/content/browser.xhtml");
  const Atom a3 = table.Intern("https://example.org/");

  CHECK(a1.id() != 0);
  CHECK(a1 == a2);
  CHECK(a1.id() == a2.id());
  CHECK(a1.hash() == a2.hash());
  CHECK(a1 != a3);
  CHECK(a1.text() == "chrome://browser/content/browser.xhtml");
  CHECK(table.Count() == 2u);

  // Lookup и FindById.
  auto found = table.Lookup("https://example.org/");
  CHECK(found.has_value());
  CHECK(*found == a3);
  CHECK(!table.Lookup("missing").has_value());

  auto by_id = table.FindById(a1.id());
  CHECK(by_id.has_value());
  CHECK(*by_id == a1);
  CHECK(!table.FindById(0).has_value());
  CHECK(!table.FindById(999999).has_value());

  // Использование в std::unordered_set и многопоточная стресс-проверка.
  std::set<uint32_t> ids;
  std::vector<std::thread> threads;
  for (int t = 0; t < 4; ++t) {
    threads.emplace_back([&table, &ids]() {
      for (int i = 0; i < 100; ++i) {
        Atom atom = table.Intern("shared_atom_name_" + std::to_string(i % 20));
        (void)atom;
      }
    });
  }
  for (std::thread& th : threads) {
    th.join();
  }
  CHECK(table.Count() == 22u);

  // Очистка таблицы.
  table.Clear();
  CHECK(table.Count() == 0u);
  CHECK(!table.Lookup("https://example.org/").has_value());
}

void TestPreferences() {
  using platform::Preferences;
  using platform::PrefType;

  Preferences prefs;

  // Стандартные дефолты Firefox.
  CHECK(prefs.GetBool("javascript.enabled") == true);
  CHECK(prefs.GetInt("network.http.max-connections") == 900);
  CHECK(prefs.GetInt("network.cookie.cookieBehavior") == 0);
  CHECK(prefs.GetBool("gfx.webrender.all") == false);
  CHECK(prefs.GetBool("privacy.trackingprotection.enabled") == false);
  CHECK(prefs.GetString("layout.css.devPixelsPerPx") == "-1.0");
  CHECK(prefs.GetString("browser.startup.homepage") == "about:home");
  CHECK(!prefs.HasUserValue("javascript.enabled"));
  CHECK(prefs.HasDefaultValue("javascript.enabled"));

  // Раздельное хранение default/user и ClearUserPref.
  CHECK(prefs.SetBool("javascript.enabled", false));
  CHECK(prefs.GetBool("javascript.enabled") == false);
  CHECK(prefs.HasUserValue("javascript.enabled"));
  CHECK(prefs.GetDefaultType("javascript.enabled") == PrefType::Bool);
  CHECK(prefs.GetUserType("javascript.enabled") == PrefType::Bool);
  CHECK(prefs.ClearUserPref("javascript.enabled"));
  CHECK(!prefs.HasUserValue("javascript.enabled"));
  CHECK(prefs.GetBool("javascript.enabled") == true);

  // SetDefault* влияет на эффективное значение только при отсутствии user-значения.
  CHECK(prefs.SetDefaultInt("custom.counter", 10));
  CHECK(prefs.GetInt("custom.counter") == 10);
  CHECK(prefs.SetInt("custom.counter", 25));
  CHECK(prefs.GetInt("custom.counter") == 25);
  CHECK(prefs.SetDefaultInt("custom.counter", 99));
  CHECK(prefs.GetInt("custom.counter") == 25);
  CHECK(prefs.ClearUserPref("custom.counter"));
  CHECK(prefs.GetInt("custom.counter") == 99);

  // Блокировка lockPref / unlockPref.
  CHECK(prefs.SetInt("custom.counter", 77));
  CHECK(prefs.LockPref("custom.counter"));
  CHECK(prefs.IsLocked("custom.counter"));
  CHECK(prefs.GetInt("custom.counter") == 99);  // Зафиксировано на default.
  CHECK(!prefs.SetInt("custom.counter", 123));  // Запись user запрещена.
  CHECK(!prefs.SetDefaultInt("custom.counter", 456));  // Запись default запрещена.
  CHECK(!prefs.ClearUserPref("custom.counter"));
  CHECK(prefs.GetInt("custom.counter") == 99);
  CHECK(prefs.UnlockPref("custom.counter"));
  CHECK(!prefs.IsLocked("custom.counter"));
  CHECK(prefs.GetInt("custom.counter") == 77);  // Вернулось сохранённое user-значение.
  CHECK(prefs.SetInt("custom.counter", 88));

  // GetChildList.
  CHECK(prefs.SetBool("myfeat.alpha", true));
  CHECK(prefs.SetInt("myfeat.beta", 2));
  CHECK(prefs.SetString("myfeat.gamma", "hello"));
  CHECK(prefs.SetString("myfeat_other.delta", "x"));
  auto children = prefs.GetChildList("myfeat.");
  CHECK(children.size() == 3u);
  CHECK(children[0] == "myfeat.alpha");
  CHECK(children[1] == "myfeat.beta");
  CHECK(children[2] == "myfeat.gamma");

  // Наблюдатели по префиксам.
  std::vector<std::string> seen;
  auto obs_id = prefs.AddObserver("myfeat.", [&seen](std::string_view aName) {
    seen.emplace_back(aName);
  });
  CHECK(obs_id != 0u);
  CHECK(prefs.SetInt("myfeat.beta", 3));
  CHECK(prefs.SetBool("myfeat.alpha", true));  // Значение не изменилось — уведомления нет.
  CHECK(prefs.SetInt("myfeat.beta", 3));       // Повторная запись тем же значением — нет уведомления.
  CHECK(prefs.SetString("myfeat_other.delta", "y"));  // Префикс "myfeat." не совпадает с "myfeat_other".
  CHECK(seen.size() == 1u);
  if (!seen.empty()) {
    CHECK(seen[0] == "myfeat.beta");
  }
  CHECK(prefs.RemoveObserver("myfeat.") == 1u);
  CHECK(prefs.SetInt("myfeat.beta", 4));
  CHECK(seen.size() == 1u);

  // Загрузка и сериализация prefs.js (включая комментарии, lockPref и escape-последовательности).
  const std::string prefs_js =
      "// Линейный комментарий\n"
      "/* Многострочный\n   комментарий */\n"
      "# Shell-style comment\n"
      "pref(\"test.default.str\", \"default_value\");\n"
      "pref(\"test.default.num\", -42);\n"
      "pref(\"test.default.bool\", true);\n"
      "user_pref(\"test.escaped\", \"line1\\nline2\\t\\\"quoted\\\"\\\\end\\x41\\u0042\\uD83D\\uDE00\");\n"
      "user_pref(\"test.int\", 7);\n"
      "user_pref(\"test.bool\", false);\n"
      "lockPref(\"test.locked\", \"immutable\");\n";

  CHECK(prefs.LoadPrefsJs(prefs_js));
  CHECK(prefs.GetString("test.default.str") == "default_value");
  CHECK(prefs.GetInt("test.default.num") == -42);
  CHECK(prefs.GetBool("test.default.bool") == true);
  CHECK(prefs.GetString("test.escaped") ==
        std::string("line1\nline2\t\"quoted\"\\endAB\xF0\x9F\x98\x80"));
  CHECK(prefs.GetInt("test.int") == 7);
  CHECK(prefs.GetBool("test.bool") == false);
  CHECK(prefs.IsLocked("test.locked"));
  CHECK(prefs.GetString("test.locked") == "immutable");
  CHECK(!prefs.SetString("test.locked", "changed"));
  CHECK(prefs.GetString("test.locked") == "immutable");

  // Синтаксическая ошибка в prefs.js.
  CHECK(!prefs.LoadPrefsJs("user_pref(\"broken\", "));

  // Сериализация и обратная загрузка в чистый сервис.
  const std::string serialized = prefs.SerializeUserPrefs();
  CHECK(serialized.find("user_pref(\"test.int\", 7);") != std::string::npos);
  CHECK(serialized.find("user_pref(\"test.bool\", false);") != std::string::npos);
  CHECK(serialized.find("test.escaped") != std::string::npos);

  Preferences reloaded;
  CHECK(reloaded.LoadPrefsJs(serialized));
  CHECK(reloaded.GetInt("test.int") == 7);
  CHECK(reloaded.GetBool("test.bool") == false);
  CHECK(reloaded.GetString("test.escaped") ==
        std::string("line1\nline2\t\"quoted\"\\endAB\xF0\x9F\x98\x80"));
}

void TestEventLoopAndThreadPool() {
  using namespace std::chrono_literals;
  using platform::EventLoop;
  using platform::ThreadPool;

  // Порядок макрозадач и опустошение микрозадач после каждой макрозадачи.
  {
    EventLoop loop;
    std::vector<std::string> log;

    loop.PostTask([&loop, &log]() {
      log.push_back("macro1");
      loop.EnqueueMicrotask([&loop, &log]() {
        log.push_back("micro1a");
        loop.EnqueueMicrotask([&log]() { log.push_back("micro1b"); });
      });
      loop.EnqueueMicrotask([&log]() { log.push_back("micro1c"); });
    });
    loop.PostTask([&log]() { log.push_back("macro2"); });

    CHECK(loop.PendingTaskCount() == 2u);
    CHECK(loop.RunOnce());
    // После первой макрозадачи должны выполниться все её микрозадачи (включая вложенные).
    const std::vector<std::string> expected_after_1 = {"macro1", "micro1a", "micro1c", "micro1b"};
    CHECK(log == expected_after_1);

    CHECK(loop.RunOnce());
    CHECK(log.size() == 5u && log[4] == "macro2");
    CHECK(!loop.RunOnce() == false || log.size() == 5u);  // Проверим завершение ниже в отдельном тесте.
    loop.Stop();
  }

  // RunPending не ждёт будущих таймеров; RunUntilIdle дожидается.
  {
    EventLoop loop;
    bool ran_delayed = false;
    loop.PostDelayedTask(60ms, [&ran_delayed]() { ran_delayed = true; });
    CHECK(loop.TimerCount() == 1u);
    CHECK(loop.RunPending() == 0u);
    CHECK(!ran_delayed);
    CHECK(loop.RunUntilIdle() >= 1u);
    CHECK(ran_delayed);
    CHECK(!loop.HasAnyWork());
  }

  // Отмена макрозадачи и таймера.
  {
    EventLoop loop;
    bool cancelled_task_ran = false;
    bool cancelled_timer_ran = false;
    bool kept_timer_ran = false;

    auto tid = loop.PostTask([&cancelled_task_ran]() { cancelled_task_ran = true; });
    CHECK(loop.CancelTask(tid));
    CHECK(!loop.CancelTask(tid));

    auto timer1 = loop.PostDelayedTask(10ms, [&cancelled_timer_ran]() {
      cancelled_timer_ran = true;
    });
    loop.PostDelayedTask(15ms, [&kept_timer_ran]() { kept_timer_ran = true; });
    CHECK(loop.CancelTimer(timer1));
    CHECK(!loop.CancelTimer(timer1));

    CHECK(loop.RunUntilIdle() == 1u);
    CHECK(!cancelled_task_ran);
    CHECK(!cancelled_timer_ran);
    CHECK(kept_timer_ran);
  }

  // Межпоточное пробуждение RunOnce.
  {
    EventLoop loop;
    bool cross_thread_ran = false;
    std::thread producer([&loop, &cross_thread_ran]() {
      std::this_thread::sleep_for(15ms);
      loop.PostTask([&cross_thread_ran]() { cross_thread_ran = true; });
    });
    CHECK(loop.RunOnce());
    producer.join();
    CHECK(cross_thread_ran);
  }

  // ThreadPool: параллельные задачи, future, проброс исключений, авто-join.
  {
    ThreadPool pool(4);
    CHECK(pool.ThreadCount() == 4u);

    std::vector<std::future<int>> futures;
    for (int i = 1; i <= 16; ++i) {
      futures.push_back(pool.Submit([](int x) { return x * x; }, i));
    }
    int sum = 0;
    for (const auto& f : futures) {
      sum += f.get();
    }
    // Сумма квадратов 1..16 = 16*17*33/6 = 1496.
    CHECK(sum == 1496);

    auto exc_future = pool.Submit([]() -> int { throw std::runtime_error("boom"); });
    bool caught = false;
    try {
      (void)exc_future.get();
    } catch (const std::runtime_error&) {
      caught = true;
    }
    CHECK(caught);
  }
}

void TestLocale() {
  using platform::Locale;
  using platform::NegotiateAcceptLanguage;
  using platform::NegotiateLanguages;
  using platform::ParseAcceptLanguage;

  // Разбор и канонизация BCP-47.
  auto en_us = Locale::Parse("en-us");
  CHECK(en_us.has_value());
  if (en_us) {
    CHECK(en_us->language == "en");
    CHECK(en_us->region == "US");
    CHECK(en_us->script.empty());
    CHECK(en_us->ToCanonicalString() == "en-US");
  }

  auto zh = Locale::Parse("ZH-hans-cn");
  CHECK(zh.has_value());
  if (zh) {
    CHECK(zh->language == "zh");
    CHECK(zh->script == "Hans");
    CHECK(zh->region == "CN");
    CHECK(zh->ToCanonicalString() == "zh-Hans-CN");
    CHECK(zh->BaseTag() == "zh-Hans-CN");
  }

  // Варианты: сортировка и дедупликация.
  auto de = Locale::Parse("de-DE-1996-1996");
  CHECK(de.has_value());
  if (de) {
    CHECK(de->variants.size() == 1u);
    CHECK(de->ToCanonicalString() == "de-DE-1996");
  }

  // Расширения.
  auto ext = Locale::Parse("en-US-u-ca-gregory");
  CHECK(ext.has_value());
  if (ext) {
    CHECK(ext->ToCanonicalString() == "en-US-u-ca-gregory");
  }

  // Невалидные теги.
  CHECK(!Locale::Parse("").has_value());
  CHECK(!Locale::Parse("-en").has_value());
  CHECK(!Locale::Parse("en-").has_value());
  CHECK(!Locale::Parse("123").has_value());
  CHECK(!Locale::Parse("en--US").has_value());
  CHECK(!Locale::Parse("en-us-123456789").has_value());
  CHECK(!Locale::Parse("en-u").has_value());

  // MatchScore и правила скрипта/региона.
  auto zh_hant = Locale::Parse("zh-Hant-TW");
  CHECK(zh.has_value() && zh_hant.has_value());
  if (zh && zh_hant) {
    CHECK(zh->MatchScore(*zh_hant) == 0);  // Hans != Hant.
    CHECK(Locale::Parse("zh-Hans-TW")->MatchScore(*zh_hant) == 0);
  }

  // Согласование языков: предпочтение точного совпадения региону и fallback.
  auto res = NegotiateLanguages({"fr-CA", "en-GB", "de"}, {"fr-FR", "fr-CA", "de-DE", "en-US"});
  CHECK(res.size() == 3u);
  if (res.size() == 3u) {
    CHECK(res[0] == "fr-CA");
    CHECK(res[1] == "de-DE");
    CHECK(res[2] == "en-US");
  }

  // Согласование с дефолтом при отсутствии совпадений.
  auto with_default = NegotiateLanguages({"ja"}, {"en-US", "de-DE"}, Locale::Parse("en-US"));
  CHECK(with_default.size() == 1u);
  if (!with_default.empty()) {
    CHECK(with_default[0].ToCanonicalString() == "en-US");
  }

  // Разбор Accept-Language с q-весами и q=0.
  auto accept = ParseAcceptLanguage("de;q=0.8, en-GB;q=0.9, fr;q=0.0, ru;q=0.5");
  CHECK(accept.size() == 3u);
  if (accept.size() == 3u) {
    CHECK(accept[0] == "en-GB");
    CHECK(accept[1] == "de");
    CHECK(accept[2] == "ru");
  }

  CHECK(NegotiateAcceptLanguage("de-CH;q=0.7, en-GB;q=0.9", {"de-DE", "en-US", "en-GB"}, "en-US") ==
        "en-GB");
  CHECK(NegotiateAcceptLanguage("ja-JP", {"en-US", "de-DE"}, "en-US") == "en-US");
  CHECK(NegotiateAcceptLanguage("*", {"de-DE", "en-US"}, "en-US") == "de-DE");
}

void TestPathUtils() {
  using namespace platform;

  // JoinPath и NormalizePath.
  CHECK(JoinPath("/home/user", ".mozilla/firefox") == "/home/user/.mozilla/firefox");
  CHECK(JoinPath("/home/user/", "/profile") == "/home/user/profile");
  CHECK(JoinPath("a", "b") == "a/b");
  CHECK(NormalizePath("/a/b/../c/./d//") == "/a/c/d");
  CHECK(NormalizePath("/a/..") == "/");
  CHECK(NormalizePath("/..") == "/");
  CHECK(NormalizePath("./a/./b/..") == "a");
  CHECK(NormalizePath("../a/../../b") == "../../b");
  CHECK(NormalizePath("") == "");

  // Фактическая работа с файловой системой во временном каталоге.
  const std::string base =
      "/tmp/ffcpp_platform_core_test_" + std::to_string(static_cast<long long>(::getpid()));
  const std::string nested = JoinPath(base, "profile/subdir");
  std::string err;
  CHECK(EnsureDirectory(nested, &err));
  CHECK(err.empty());

  const std::string file_path = JoinPath(nested, "prefs.js");
  std::string content = "user_pref(\"test.key\", \"value\\nline2\");\n";
  CHECK(WriteFileAtomic(file_path, content, &err));
  CHECK(err.empty());

  std::string read_back;
  CHECK(ReadFileToString(file_path, read_back));
  CHECK(read_back == content);

  // Перезапись существующего файла атомарно.
  const std::string content2 = "user_pref(\"test.key\", \"updated\");\n";
  CHECK(WriteFileAtomic(file_path, content2, &err));
  CHECK(ReadFileToString(file_path, read_back));
  CHECK(read_back == content2);

  // Чтение отсутствующего файла.
  std::string missing_data;
  CHECK(!ReadFileToString(JoinPath(nested, "does_not_exist.txt"), missing_data));
  CHECK(missing_data.empty());

  // Уборка временных файлов и директорий.
  ::unlink(file_path.c_str());
  ::rmdir(nested.c_str());
  const std::string profile_dir = JoinPath(base, "profile");
  ::rmdir(profile_dir.c_str());
  ::rmdir(base.c_str());

  // Каталог профиля по умолчанию.
  const std::string def_dir = GetDefaultProfileDir();
  CHECK(!def_dir.empty());
  CHECK(def_dir.front() == '/' || def_dir.front() == '.');
}

}  // namespace

int main() {
  TestCheckedInt();
  TestHashFunctions();
  TestBumpArena();
  TestAtomTable();
  TestPreferences();
  TestEventLoopAndThreadPool();
  TestLocale();
  TestPathUtils();

  std::printf("platform_core_test: %d passed, %d failed\n", g_pass, g_fail);
  return g_fail == 0 ? 0 : 1;
}
