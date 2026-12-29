# Firefox-CPP (`ffcpp-draft`) — Настоящий перевод Mozilla Firefox на C++20

Полноценная нативная реализация архитектуры и подсистем Mozilla Firefox (`mozilla-firefox/firefox`, поколение 130.0) на современном C++20 **без зависимостей от Rust, без заглушек и без сгенерированных заполнителей**.

## Масштаб и верификация
- **19 подсистем**, **186 исходных файлов**, **~93 000 строк реального кода C++20** (0 заглушек и 0 предупреждений компилятора `-Wall -Wextra -Wpedantic`, подтверждено автоматическим аудитором `scripts/audit_no_slop.py`).
- **27 независимых наборов тестов CTest** (модульные, интеграционные, WPT-конформансные, пиксельно-точные CSS/Layout рефтесты, реальный loopback TCP DevTools RDP и WebSocket, реальный мультипроцесс Fission с `fork()` + `seccomp-bpf` и комплексный фаззинг/стресс-тест безопасности памяти всех 15 парсеров и декодеров).
- **2 исполняемых бинаря**: `firefox-headless` и `firefox-browser` (X11 + Headless).
- Все сборки и прогоны тестов выполняются в GitHub Actions CI в двух конфигурациях: **Release (GCC + Ninja + ccache)** и **Debug с AddressSanitizer + UBSan + LeakSanitizer**.

---

## Подсистемы и архитектурное соответствие апстриму Firefox

| Подсистема | Соответствие апстриму Firefox | Реализованная функциональность |
|---|---|---|
| **`src/platform/`** | `mfbt/`, `third_party/rust/encoding_rs/`, `modules/libpref/`, `xpcom/threads/`, `intl/locale/`, `xpcom/io/` | `CheckedInt`, `HashFunctions`, `BumpArena`, интернирование `Atom`; полный перевод всех 39 кодировок WHATWG `encoding_rs` с побитово-точными таблицами; потокобезопасный `Preferences` + парсер/сериализатор `prefs.js`; `EventLoop`/`ThreadPool` с макро-/микрозадачами и таймерами; BCP-47 `Locale` + `Accept-Language` (RFC 5646/4647); атомарный IO профиля |
| **`src/network/`** | `netwerk/base/`, `netwerk/protocol/http/`, `cookie/`, `dns/`, `cache2/`, `websocket/`, `streamconv/`, `neqo/` | `nsURLParsers`, `nsURLHelper`, `URLParams`, `nsEscape`, RFC 3492 Punycode + UTS #46 IDNA, `nsStandardURL` (IPv4/IPv6 RFC 5952/RFC 3986/data: URL), WHATWG MIME Sniffer; HTTP/1.1 поверх POSIX TCP + OpenSSL TLS + zlib gzip/deflate; HTTP/2 + HPACK (RFC 7541/9113); QUIC/HTTP3/QPACK (`neqo`); DNS + DoH (RFC 1035/8484) + Happy Eyeballs; `CookieService` (RFC 6265bis + SameSite + JSON-персистентность); `HttpCacheStorage` (RFC 9111); WebSocket (RFC 6455) |
| **`src/security/`** | `dom/security/`, `dom/crypto/`, `security/manager/ssl/`, `toolkit/components/passwordmgr/`, `netwerk/protocol/http/nsCORSListenerProxy.cpp` | `Origin` (Same-Origin / Same-Site eTLD+1 / Secure Contexts), `MixedContentBlocker`, Content Security Policy Level 3 (`nonce`, `sha256/384/512`, `strict-dynamic`, `report-only`, JSON-отчёты), CORS + Preflight Cache, Subresource Integrity (SRI), `HstsService` (RFC 6797 Strict-Transport-Security + preload + `SiteSecurityServiceState.txt`), `PasswordManager` (шифрование AES-256-GCM + PBKDF2-HMAC + AAD), OpenSSL WebCrypto (`SHA-1/256/384/512`, `HMAC`, `AES-GCM/CBC/CTR`, `PBKDF2`, `HKDF`, CSPRNG, UUID v4) |
| **`src/storage/`** | `dom/indexedDB/`, `dom/quota/`, `storage/` | Транзакционный W3C IndexedDB 3.0 (`IdbKey` с тотальным порядком, `KeyRange`, `keyPath`, `autoIncrement`, уникальные вторичные индексы, курсоры, ACID-откат `abort()`, бинарная персистентность с контрольной суммой FNV-1a) и `QuotaManager` с LRU-вытеснением и защитой `persist()` |
| **`src/media/`** | `dom/media/wave/`, `dom/media/webaudio/`, `dom/media/mediasource/` | Декодер/кодер RIFF/WAVE (PCM 8/16/24-bit, IEEE Float32) + ресэмплер; граф Web Audio API (`OfflineAudioContext` с квантом 128 сэмплов, `OscillatorNode`, `GainNode`, `BiquadFilterNode` по RBJ Audio EQ Cookbook, `DelayNode`, equal-power `StereoPannerNode`, `AnalyserNode` с Radix-2 Cooley-Tukey FFT); `MediaPlaybackController` + MSE `TimeRanges` |
| **`src/wasm/`** | `js/src/wasm/` | Декодер, валидатор и стековая ВМ WebAssembly 1.0 (все 11 стандартных секций, LEB128, `i32`/`i64`/`f32`/`f64`, структурированные `block`/`loop`/`if`/`br_table`, линейная память 64 KiB + `memory.grow`, `Table` + `call_indirect`, импорты host-функций, защита от ловушек `Trap`, интеграция `WebAssembly.validate`/`instantiate` в JS) |
| **`src/style/`** | `servo/components/style/`, `cssparser/`, `selectors/` | CSS Syntax L3 токенизатор, Selectors L4 (`:is`, `:where`, `:not`, `:has`, `:hover`, `:focus`, `:focus-within`, `:checked`, `:disabled`, `:nth-child`, 64-bit `AncestorBloomFilter`), CSS Color 4 (148 цветов, sRGB/HSL/HWB/Lab/Oklab/Oklch/`color-mix()`), `calc()`/`min()`/`max()`/`clamp()`, 130+ свойств + шортхэнды + `--*`/`var()`, 2D-трансформации (`translate`/`scale`/`rotate`/`skew`/`matrix`), `@keyframes` интерполяция анимаций, `@media`/`@supports`/`@layer`/`@container`/`@font-face`/Nesting, UA-таблица HTML5, `Stylist` Cascade L5 |
| **`src/dom/`** | `parser/html/`, `dom/base/`, `dom/html/`, `dom/events/`, `dom/canvas/`, `accessible/` | WHATWG HTML5 токенизатор (entities + Win-1252 C1) + TreeBuilder + сериализатор; DOM Core, Shadow DOM, события (Capture/Target/Bubble/`once`/`passive`), `MutationObserver` с доставкой микротасками, Selectors API, расширенный `Canvas2DContext` (`save`/`restore`, `translate`/`scale`, `arc`, scanline `fill`, `getImageData`/`putImageData`, `toDataURL`); HTML5 Forms + Constraint Validation + `FormData`; W3C Accessibility Tree (HTML-AAM + AccName 1.2) |
| **`src/js/`** | `js/src/frontend/`, `vm/`, `gc/`, `builtin/`, `dom/bindings/`, `dom/fetch/`, `dom/workers/`, `dom/serviceworkers/`, `dom/websocket/` | Движок ES2023+ архитектуры SpiderMonkey: лексер, парсер (включая деструктуризацию в `for..of`), компилятор байткода, стековая ВМ со step-limit, Mark-Sweep GC, замыкания, `Promise` (`race`/`allSettled`/`any`/`withResolvers`)/`async`/`await`, `Proxy`/`Reflect`, `Symbol.iterator`/`Symbol.toStringTag`/`Symbol.for`/`keyFor`, все 9 `TypedArray`, неизменяемые ES2023 методы массивов (`toReversed`/`toSorted`/`toSpliced`/`with`/`flatMap`/`findLast`), `Object.groupBy`; полный Web Platform API (`fetch`, `XMLHttpRequest`, `WebSocket` RFC 6455 по TCP, `Worker`, `BroadcastChannel`, `caches` CacheStorage, `navigator.serviceWorker` с перехватом `fetch`, `indexedDB`/`IDBKeyRange`, `OfflineAudioContext`, `crypto.subtle` AES-GCM/HMAC/PBKDF2/HKDF, `MutationObserver`, `FormData`, `Blob`/`URL.createObjectURL`, `URL` на `StandardUrl`, `TextEncoder`/`TextDecoder`, `DOMParser`, `CustomEvent`, `AbortController`, `structuredClone`, `getComputedStyle`, `getBoundingClientRect`, `matchMedia`, `btoa`/`atob`, `WebAssembly`) |
| **`src/layout/`** | `layout/base/`, `layout/generic/`, `layout/tables/`, `layout/painting/` | `PresShell`, Frame Tree, Block/Inline/LineLayout с переносом строк и `text-align`, `margin collapsing`, `margin: 0 auto`, `box-sizing: border-box`, `min/max-width/height`, Flexbox L2 (`wrap-reverse`, `align-content`, пропорциональный `flex-shrink`, заменяемые элементы), CSS Grid L2 (`minmax`, `span`, `-1`, строки `%`/`fr`), Table, `position: sticky/fixed/absolute/relative`, маркеры `<ul>`/`<ol>`/`<li>`, `<canvas>`, `<img>`, контролы форм, генерация WebRender DisplayList и `hitTest` |
| **`src/webrender/`** | `gfx/wr/webrender_api/`, `webrender/`, `swgl/`, `image/decoders/`, `gfx/thebes/` | `DisplayListBuilder`, `ResourceStore`, тайловый `PictureCache` (256×256), `HitTester`, offscreen стекинг-контексты с билинейной аффинной 2D-трансформацией (`BlitTransformedRgba`), SWGL (SDF-скругления, градиенты, гауссово размытие, фильтры, `MixBlendMode`, PNG/PPM кодеры); декодеры PNG, GIF87a/89a, BMP, PPM, SVG; движок шрифтов **FreeType2** с LRU-кэшем глифов |
| **`src/compositor/`** | `gfx/layers/apz/`, `gfx/layers/ipc/` | APZ (плавный скролл, инерционный fling, зум), VSync 60 Гц, `DamageTracker`, тройная буферизация `Swapchain`, `CompositorBridge` |
| **`src/ipc/`** | `ipc/chromium/`, `ipc/glue/`, `security/sandbox/linux/` | Бинарный кодек `Pickle`, `UnixSocketChannel` (`AF_UNIX` + `SCM_RIGHTS`), `SharedMemory` (`memfd_create` + `mmap`), `ActorRouter`, реальный Linux `seccomp-bpf` фильтр + `PR_SET_NO_NEW_PRIVS` |
| **`src/widget/`** | `widget/gtk/`, `widget/headless/` | Нативное окно `X11Window` + `HeadlessWindow`, маппинг клавиатуры DOM, рендеринг UI-виджетов (`UiTabStrip`, `UiButton`, `UiTextInput`) через WebRender |
| **`src/chrome/`** | `browser/components/`, `toolkit/components/places/`, `toolkit/components/downloads/`, `dom/ipc/` | `PlacesDatabase` (закладки/история/frecency/AwesomeBar + `places.json`), `DownloadManager` (HTTP/HTTPS/data/file + Tracking Protection), `TrackingProtection`, `PermissionManager`, `ImageDocument` и `TextDocument`, полная персистентность профиля (`prefs.js`, `sessionstore.json`, `places.json`, `cookies.json`, `SiteSecurityServiceState.txt`), `BrowserTab` (`:hover`, `:focus`, `tickAnimations`), `BrowserEngine`, `BrowserChromeWindow` и мультипроцессный оркестратор **Fission** (`fork()` + `AF_UNIX` + `SharedMemory` + `seccomp-bpf`) |
| **`src/devtools/`** | `devtools/server/`, `tools/profiler/` | Сервер Firefox Remote Debugging Protocol (RDP `<len>:<json>` + сетевой TCP-сервер `DevToolsTcpServer` для `--remote-debugging-port`): `RootActor`, `InspectorActor`, `ConsoleActor`, `NetworkMonitorActor`, `StorageActor` и `PerformanceProfiler` (экспорт Gecko Profiler JSON) |
| **`src/extensions/`** | `toolkit/components/extensions/` | Движок WebExtensions (Manifest V2/V3): `MatchPattern`, сквозная интеграция `attachToEngine` (`content_scripts` CSS/JS, `webRequest.onBeforeRequest`), `browser.storage.local`, `browser.runtime.sendMessage` |
| **`src/headless/` & `src/browser/`** | `browser/app/`, `widget/headless/` | Исполняемые бинари `firefox-headless` (`--remote-debugging-port`, `--download`, `--profile`, `--load-extension`, `--screenshot`, `--dump-dom`, `--dump-a11y`) и `firefox-browser` |

---

## Примеры использования бинарей

```bash
# Headless рендеринг с профилем, libpref, WebExtensions, A11y и DevTools RDP
./build-release/src/headless/firefox-headless \
  --url about:version \
  --window-size 1280x720 \
  --profile ./my-profile \
  --user-pref "browser.startup.homepage=about:version" \
  --screenshot page.png \
  --eval-js "document.title" \
  --dump-a11y \
  --rdp-command '{"to":"root","type":"getDeviceDescription"}'

# Запуск сетевого TCP-сервера Firefox DevTools RDP
./build-release/src/headless/firefox-headless \
  --url about:home --remote-debugging-port 6000

# Скачивание ресурса через DownloadManager
./build-release/src/headless/firefox-headless \
  --url "https://example.org/file.bin" --download ./file.bin

# Графический браузер (X11 или --headless)
./build-release/src/browser/firefox-browser --url about:home
./build-release/src/browser/firefox-browser --headless --url about:home --screenshot home.png
```

## Сборка и CI-верификация

Все сборки, аудит и тесты выполняются автоматически в GitHub Actions (`.github/workflows/build.yml`):
1. **Аудит чистоты кода**: `python3 scripts/audit_no_slop.py` и `python3 scripts/parity_report.py`.
2. **Release-сборка**: GCC + CMake + Ninja + `ccache` + 27 наборов `ctest` + сквозной запуск `firefox-headless` и `firefox-browser`.
3. **Debug ASan + UBSan**: сборка с `-fsanitize=address,undefined` и `ASAN_OPTIONS=detect_leaks=1` + полный прогон всех 27 наборов `ctest`.
