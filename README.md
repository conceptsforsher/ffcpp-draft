# Firefox-CPP (`ffcpp-draft`) — Настоящий перевод Mozilla Firefox на C++20

Полноценная нативная реализация архитектуры и подсистем Mozilla Firefox (`mozilla-firefox/firefox`, поколение 130.0) на современном C++20 **без зависимостей от Rust, без заглушек и без сгенерированных заполнителей**.

## Масштаб и верификация
- **19 подсистем**, **179+ исходных файлов**, **>85 000 строк реального кода C++20** (0 заглушек, подтверждено автоматическим аудитором `scripts/audit_no_slop.py`).
- **23 независимых набора тестов CTest** (модульные, интеграционные, WPT-конформансные, пиксельно-точные рефтесты и реальные мультипроцессные тесты с `fork()` + `seccomp-bpf`).
- **2 исполняемых бинаря**: `firefox-headless` и `firefox-browser` (X11 + Headless).
- Все сборки и прогоны тестов выполняются в GitHub Actions CI в двух конфигурациях: **Release (GCC + Ninja + ccache)** и **Debug с AddressSanitizer + UBSan + LeakSanitizer**.

---

## Подсистемы и архитектурное соответствие апстриму Firefox

| Подсистема | Соответствие апстриму Firefox | Реализованная функциональность |
|---|---|---|
| **`src/platform/`** | `mfbt/`, `third_party/rust/encoding_rs/`, `modules/libpref/`, `xpcom/threads/`, `intl/locale/`, `xpcom/io/` | `CheckedInt`, `HashFunctions`, `BumpArena`, интернирование `Atom`; полный перевод всех 39 кодировок WHATWG `encoding_rs` с побитово-точными таблицами; потокобезопасный `Preferences` + парсер/сериализатор `prefs.js`; `EventLoop`/`ThreadPool` с макро-/микрозадачами и таймерами; BCP-47 `Locale` + `Accept-Language` (RFC 5646/4647); атомарный IO профиля |
| **`src/network/`** | `netwerk/base/`, `netwerk/protocol/http/`, `cookie/`, `dns/`, `cache2/`, `websocket/`, `streamconv/`, `neqo/` | `nsURLParsers`, `nsURLHelper`, `URLParams`, `nsEscape`, RFC 3492 Punycode + UTS #46 IDNA, `nsStandardURL` (IPv4/IPv6 RFC 5952/RFC 3986/data: URL), WHATWG MIME Sniffer; HTTP/1.1 поверх POSIX TCP + OpenSSL TLS + zlib gzip/deflate; HTTP/2 + HPACK (RFC 7541/9113); QUIC/HTTP3/QPACK (`neqo`); DNS + DoH (RFC 1035/8484) + Happy Eyeballs; `CookieService` (RFC 6265bis + SameSite); `HttpCacheStorage` (RFC 9111); WebSocket (RFC 6455) |
| **`src/security/`** | `dom/security/`, `dom/crypto/`, `netwerk/protocol/http/nsCORSListenerProxy.cpp` | `Origin` (Same-Origin / Same-Site eTLD+1 / Secure Contexts), `MixedContentBlocker`, Content Security Policy Level 3 (`nonce`, `sha256/384/512`, `strict-dynamic`, `report-only`, JSON-отчёты), CORS + Preflight Cache, Subresource Integrity (SRI с приоритетом `sha512 > sha384 > sha256`), OpenSSL WebCrypto (`SHA-1/256/384/512`, `HMAC`, `AES-GCM/CBC/CTR`, `PBKDF2`, RFC 5869 `HKDF`, `RAND_bytes`, UUID v4) |
| **`src/storage/`** | `dom/indexedDB/`, `dom/quota/`, `storage/` | Транзакционный W3C IndexedDB 3.0 (`IdbKey` с тотальным порядком, `KeyRange`, `keyPath`, `autoIncrement`, уникальные вторичные индексы, курсоры, ACID-откат `abort()`, бинарная персистентность с контрольной суммой FNV-1a) и `QuotaManager` с LRU-вытеснением и защитой `persist()` |
| **`src/media/`** | `dom/media/wave/`, `dom/media/webaudio/`, `dom/media/mediasource/` | Декодер/кодер RIFF/WAVE (PCM 8/16/24-bit, IEEE Float32) + ресэмплер; граф Web Audio API (`OfflineAudioContext` с квантом 128 сэмплов, `OscillatorNode`, `GainNode`, `BiquadFilterNode` по RBJ Audio EQ Cookbook, `DelayNode`, equal-power `StereoPannerNode`, `AnalyserNode` с Radix-2 Cooley-Tukey FFT); `MediaPlaybackController` + MSE `TimeRanges` |
| **`src/wasm/`** | `js/src/wasm/` | Декодер, валидатор и стековая ВМ WebAssembly 1.0 (все 11 стандартных секций, LEB128, `i32`/`i64`/`f32`/`f64`, структурированные `block`/`loop`/`if`/`br_table`, линейная память 64 KiB + `memory.grow`, `Table` + `call_indirect`, импорты host-функций, защита от ловушек `Trap`, интеграция `WebAssembly.validate`/`instantiate` в JS) |
| **`src/style/`** | `servo/components/style/`, `cssparser/`, `selectors/` | CSS Syntax L3 токенизатор, Selectors L4 (`:is`, `:where`, `:not`, `:has`, `:nth-child`, 64-bit `AncestorBloomFilter`), CSS Color 4 (148 цветов, sRGB/HSL/HWB/Lab/Oklab/Oklch/`color-mix()`), `calc()`/`min()`/`max()`/`clamp()`, 120+ свойств + шортхэнды + `--*`/`var()`, `@media`/`@supports`/`@layer`/`@container`/`@keyframes`/`@font-face`/Nesting, UA-таблица HTML5, `Stylist` Cascade L5 |
| **`src/dom/`** | `parser/html/`, `dom/base/`, `dom/html/`, `dom/events/`, `dom/canvas/`, `accessible/` | WHATWG HTML5 токенизатор (entities + Win-1252 C1) + TreeBuilder + сериализатор; DOM Core, Shadow DOM, события (Capture/Target/Bubble/`once`/`passive`), `MutationObserver`, Selectors API, `Canvas2DContext`; HTML5 Forms + Constraint Validation + `FormData` (`urlencoded`/`multipart`); W3C Accessibility Tree (HTML-AAM + AccName 1.2) |
| **`src/js/`** | `js/src/frontend/`, `vm/`, `gc/`, `builtin/`, `dom/bindings/`, `dom/fetch/` | Движок ES2023 архитектуры SpiderMonkey: лексер, парсер, однопроходный компилятор байткода, стековая ВМ, Mark-Sweep GC, замыкания, `Promise`/`async`/`await`, микротаски, таймеры, полная стандартная библиотека (`Object`/`Array`/`String`/`Map`/`Set`/`RegExp`/`Date`/`TypedArray`/`JSON`) + Web Platform API (`fetch`, `XMLHttpRequest`, `Headers`, `URL`, `URLSearchParams`, `TextEncoder`/`TextDecoder` на все 39 кодировок, `crypto.subtle`, `DOMParser`, `CustomEvent`, `AbortController`, `structuredClone`, `getComputedStyle`, `WebAssembly`, `navigator`, `location`, `performance`) |
| **`src/layout/`** | `layout/base/`, `layout/generic/`, `layout/tables/`, `layout/painting/` | `PresShell`, Frame Tree, Block/Inline/LineLayout с переносом строк и `text-align`, `margin collapsing`, `margin: 0 auto`, `box-sizing: border-box`, `min/max-width/height`, Flexbox, CSS Grid, Table, Positioned/z-index, `<canvas>`, `<img>`, визуальные контролы форм (`<input>`, checkbox, radio, `<hr>`), генерация WebRender DisplayList и `hitTest` |
| **`src/webrender/`** | `gfx/wr/webrender_api/`, `webrender/`, `swgl/`, `image/decoders/`, `gfx/thebes/` | `DisplayListBuilder`, `ResourceStore`, тайловый `PictureCache` (256×256), `HitTester`, стекинг-контексты, программный растеризатор SWGL (SDF-скругления, градиенты, гауссово размытие, фильтры, `MixBlendMode`, PNG/PPM кодеры); декодеры PNG (zlib + все 5 фильтров), GIF87a/89a (LZW), BMP 24/32, PPM P6/P3, SVG; движок шрифтов **FreeType2** с LRU-кэшем глифов и 8-битным сглаживанием |
| **`src/compositor/`** | `gfx/layers/apz/`, `gfx/layers/ipc/` | APZ (плавный скролл, инерционный fling, зум), VSync 60 Гц, `DamageTracker`, тройная буферизация `Swapchain`, `CompositorBridge` |
| **`src/ipc/`** | `ipc/chromium/`, `ipc/glue/`, `security/sandbox/linux/` | Бинарный кодек `Pickle`, `UnixSocketChannel` (`AF_UNIX` + передача FD через `SCM_RIGHTS`), `SharedMemory` (`memfd_create` + `mmap`), `ActorRouter`, реальный Linux `seccomp-bpf` фильтр + `PR_SET_NO_NEW_PRIVS` |
| **`src/widget/`** | `widget/gtk/`, `widget/headless/` | Нативное окно `X11Window` + `HeadlessWindow`, маппинг клавиатуры DOM, рендеринг UI-виджетов (`UiTabStrip`, `UiButton`, `UiTextInput`) через WebRender |
| **`src/chrome/`** | `browser/components/`, `toolkit/components/places/`, `dom/ipc/` | `PlacesDatabase` (закладки/история/frecency/AwesomeBar), `TrackingProtection`, `PermissionManager`, `BrowserTab`, `BrowserEngine` (Necko + `encoding_rs` + CSP3 + SRI + MixedContent + `libpref` + SessionStore JSON + встроенные `about:home`/`blank`/`version`/`networking`/`config`/`memory`), `BrowserChromeWindow` и мультипроцессный оркестратор **Fission** (`ContentProcess` поверх `fork()` + `AF_UNIX` + `SharedMemory` + `seccomp-bpf`) |
| **`src/devtools/`** | `devtools/server/`, `tools/profiler/` | Сервер Firefox Remote Debugging Protocol (RDP `<len>:<json>`): `RootActor`, `InspectorActor`, `ConsoleActor`, `NetworkMonitorActor`, `StorageActor` и `PerformanceProfiler` (маркеры фаз + p50/p95/max + экспорт Gecko Profiler JSON) |
| **`src/extensions/`** | `toolkit/components/extensions/` | Движок WebExtensions (Manifest V2/V3): `MatchPattern`/`MatchPatternSet`, инъекция `content_scripts` (CSS + JS) в `BrowserTab`, `webRequest.onBeforeRequest`, `browser.storage.local` и `browser.runtime.sendMessage` |
| **`src/headless/` & `src/browser/`** | `browser/app/`, `widget/headless/` | Исполняемые бинари `firefox-headless` и `firefox-browser` |

---

## Примеры использования бинарей

```bash
# Headless рендеринг с профилем, настройками libpref, A11y и DevTools RDP
./build-release/src/headless/firefox-headless \
  --url about:version \
  --window-size 1280x720 \
  --profile ./my-profile \
  --user-pref "browser.startup.homepage=about:version" \
  --screenshot page.png \
  --eval-js "document.title" \
  --dump-a11y \
  --rdp-command '{"to":"root","type":"getDeviceDescription"}'

# Графический браузер (X11 или --headless)
./build-release/src/browser/firefox-browser --url about:home
./build-release/src/browser/firefox-browser --headless --url about:home --screenshot home.png
```

## Сборка и CI-верификация

Все сборки, аудит и тесты выполняются автоматически в GitHub Actions (`.github/workflows/build.yml`):
1. **Аудит чистоты кода**: `python3 scripts/audit_no_slop.py` и `python3 scripts/parity_report.py`.
2. **Release-сборка**: GCC + CMake + Ninja + `ccache` + 23 набора `ctest` + сквозной запуск `firefox-headless` и `firefox-browser`.
3. **Debug ASan + UBSan**: сборка с `-fsanitize=address,undefined` и `ASAN_OPTIONS=detect_leaks=1` + полный прогон всех 23 наборов `ctest`.
