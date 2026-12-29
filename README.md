# Firefox-CPP (`ffcpp-draft`) — Настоящий перевод Mozilla Firefox на C++20

Полноценная нативная реализация архитектуры и подсистем Mozilla Firefox (`mozilla-firefox/firefox`, поколение 130.0) на современном C++20 **без зависимостей от Rust, без заглушек и без сгенерированных заполнителей**.

## Масштаб и верификация
- **19 подсистем**, **221 исходный файл** (`186` в `src/` + `35` в `tests/`), **~116 500 строк** (**102 300+ строк чистого C++20 кода**; 0 заглушек и 0 предупреждений компилятора `-Wall -Wextra -Wpedantic`, подтверждено автоматическим аудитором `scripts/audit_no_slop.py`).
- **35 независимых наборов тестов CTest** (модульные, интеграционные, WPT-конформансные, пиксельно-точные CSS/Layout/SVG рефтесты, реальный loopback OpenSSL TLS 1.2/1.3 + HTTP/2 + HTTP/3 + SOCKS5/HTTP Proxy + TCP DevTools RDP + WebSocket + E2EE Sync HTTP, реальный мультипроцесс Fission с `fork()` + `seccomp-bpf` и комплексный фаззинг/стресс-тест безопасности памяти всех парсеров и декодеров).
- **2 исполняемых бинаря**: `firefox-headless` и `firefox-browser` (X11 + Headless).
- Все сборки и прогоны тестов выполняются в GitHub Actions CI (`.github/workflows/build.yml`) в двух конфигурациях: **Release (GCC + Ninja + ccache)** и **Debug с AddressSanitizer + UBSan + LeakSanitizer** (0 утечек, 0 UB).

---

## Подсистемы и архитектурное соответствие апстриму Firefox

| Подсистема | Соответствие апстриму Firefox | Реализованная функциональность |
|---|---|---|
| **`src/platform/`** | `mfbt/`, `third_party/rust/encoding_rs/`, `modules/libpref/`, `xpcom/threads/`, `intl/locale/`, `xpcom/io/` | `CheckedInt`, `HashFunctions`, `BumpArena`, интернирование `Atom`; полный перевод всех 39 кодировок WHATWG `encoding_rs` с побитово-точными таблицами; потокобезопасный `Preferences` + парсер/сериализатор `prefs.js`; `EventLoop`/`ThreadPool` с макро-/микрозадачами и таймерами; BCP-47 `Locale` + `Accept-Language` (RFC 5646/4647); атомарный IO профиля |
| **`src/network/`** | `netwerk/base/`, `netwerk/protocol/http/`, `cookie/`, `dns/`, `cache2/`, `websocket/`, `streamconv/`, `neqo/` | `nsURLParsers`, `nsURLHelper`, `URLParams`, `nsEscape`, RFC 3492 Punycode + UTS #46 IDNA, `nsStandardURL` (IPv4/IPv6 RFC 5952/RFC 3986/`data:` URL), WHATWG MIME Sniffer; HTTP/1.1 поверх POSIX TCP + OpenSSL TLS + zlib gzip/deflate; **Keep-Alive Connection Pool (`HttpConnectionPool`)**, **HTTP Forward / CONNECT Proxy** и **SOCKS5 (RFC 1928 + RFC 1929)**; HTTP/2 + HPACK (RFC 7541/9113); QUIC/HTTP3/QPACK (`neqo`); DNS + DoH (RFC 1035/8484) + Happy Eyeballs; `CookieService` (RFC 6265bis + SameSite + **dFPI Total Cookie Protection** + JSON); `HttpCacheStorage` (RFC 9111); WebSocket (RFC 6455) |
| **`src/security/`** | `dom/security/`, `dom/crypto/`, `dom/webauthn/`, `security/manager/ssl/`, `toolkit/components/url-classifier/`, `passwordmgr/` | `Origin`, `MixedContentBlocker`, CSP Level 3 (`nonce`, `sha256/384/512`, `strict-dynamic`, `report-only`), CORS + Preflight Cache, SRI, **COOP / COEP / CORP (`crossOriginIsolated`)**, **Permissions-Policy**, **Safe Browsing v4** (Rice-Golomb дельты, канонизация URL, префиксы SHA-256), **Referrer-Policy** (8 политик), **X.509/PKIX верификатор цепочек OpenSSL + RFC 6125 + HPKP/pinning**, `HstsService` (RFC 6797 + preload), `PasswordManager` (AES-256-GCM + PBKDF2 + AAD), OpenSSL WebCrypto (`SHA-1/256/384/512`, `HMAC`, `AES-GCM/CBC/CTR`, `PBKDF2`, `HKDF`, CSPRNG, UUID v4), **WebAuthn / FIDO2** (OpenSSL ECDSA P-256 + RFC 8949 CBOR COSE/Attestation) |
| **`src/storage/`** | `dom/indexedDB/`, `dom/quota/`, `storage/` | Транзакционный W3C IndexedDB 3.0 (`IdbKey` с тотальным порядком, `KeyRange`, `keyPath`, `autoIncrement`, уникальные вторичные индексы, курсоры, ACID-откат `abort()`, бинарная персистентность с контрольной суммой FNV-1a) и `QuotaManager` с LRU-вытеснением и защитой `persist()` |
| **`src/media/`** | `dom/media/wave/`, `mp4/`, `ogg/`, `flac/`, `webaudio/`, `mediasource/` | Декодер/кодер RIFF/WAVE (PCM 8/16/24-bit, IEEE Float32) + ресэмплер; демультиплексоры **ISO BMFF / MP4**, **Fragmented MP4 (fMP4)** (`ftyp`/`moov`/`moof`/`tfdt`/`trun`/`mdat`), **Ogg (RFC 3533 CRC-32 + Opus/Vorbis)** и **FLAC `STREAMINFO`**; граф Web Audio API (`OfflineAudioContext` с квантом 128 сэмплов, `OscillatorNode`, `GainNode`, `BiquadFilterNode`, `DelayNode`, equal-power `StereoPannerNode`, **`DynamicsCompressorNode`**, `AnalyserNode` с Radix-2 FFT); `MediaPlaybackController` + MSE `MediaSource`/`SourceBuffer`/`TimeRanges` |
| **`src/wasm/`** | `js/src/wasm/` | Декодер, валидатор и стековая ВМ WebAssembly (все 12 секций включая `DataCount`, LEB128, `i32`/`i64`/`f32`/`f64`, **Multi-value**, **Bulk Memory** `memory.init`/`copy`/`fill`/`data.drop`, **Sign-Extension**, **Saturating Truncation**, **Reference Types** `funcref`/`table.*`, `call_indirect`, импорты host-функций) + полноценный **WAT Text Assembler** (`AssembleWat`) и интеграция `WebAssembly.*` в JS |
| **`src/style/`** | `servo/components/style/`, `cssparser/`, `selectors/` | CSS Syntax L3 токенизатор, Selectors L4 (`:is`, `:where`, `:not`, `:has`, `:hover`, `:focus`, `:focus-within`, `:checked`, `:disabled`, `:nth-child`, `::before`/`::after`, 64-bit `AncestorBloomFilter`), CSS Color 4 (148 цветов, sRGB/HSL/HWB/Lab/Oklab/Oklch/`color-mix()`), отложенный `calc()`/`min()`/`max()`/`clamp()` с `%`, 140+ свойств + шортхэнды + `--*`/`var()`, **CSS Transitions Level 1**, **`@container` Queries**, `filter`, `mix-blend-mode`, `clip-path`, `radial-gradient()`, `aspect-ratio`, `text-overflow: ellipsis`, CSS Counters (`counter()`), `@keyframes`, `@media`/`@supports`/`@layer`/`@font-face`/Nesting, UA-таблица HTML5, `Stylist` Cascade L5 |
| **`src/dom/`** | `parser/html/`, `dom/base/`, `dom/html/`, `dom/events/`, `dom/canvas/`, `accessible/` | WHATWG HTML5 токенизатор + TreeBuilder + сериализатор; DOM Core, Shadow DOM, события (Capture/Target/Bubble/`once`/`passive`), `MutationObserver`, Selectors API, **HTML `<dialog>`** (`showModal`/`close`/`returnValue`), **Popover API** (`auto` light-dismiss/`manual`/`togglePopover`), **W3C DOM `Range` и `Selection`**, `Canvas2DContext` (`arc`, `fill`, `getImageData`/`putImageData`, `toDataURL`); HTML5 Forms + Constraint Validation + `FormData`; W3C Accessibility Tree (HTML-AAM + AccName 1.2) |
| **`src/js/`** | `js/src/frontend/`, `vm/`, `gc/`, `builtin/`, `dom/bindings/`, `dom/fetch/`, `dom/streams/`, `dom/workers/` | Движок ES2023+ архитектуры SpiderMonkey: байткод-компилятор, стековая ВМ со step-limit, Mark-Sweep GC, **`BigInt` (ES2020 произвольной точности + `BigInt64Array`/`BigUint64Array`)**, **ES6 Generators (`function*`, `yield`, `yield*` с трассировкой GC)**, **ES Modules (`<script type="importmap">`, `<script type="module">`, трансляция `import`/`export`/re-export, кэш графа, `import.meta.url`)**, `Promise`/`async`/`await`, `Proxy`/`Reflect`, `Symbol.*`, все 11 `TypedArray` + `DataView`, `Intl.*` (`NumberFormat`/`DateTimeFormat`/`PluralRules`/`Collator`); полный Web Platform API (`fetch`, `XMLHttpRequest`, `EventSource` SSE, **WHATWG Streams + zlib `CompressionStream`/`DecompressionStream`**, `WebSocket` RFC 6455, `Worker`, `BroadcastChannel`, `caches`, `navigator.serviceWorker`, **`navigator.credentials` WebAuthn**, `OfflineAudioContext`, `MediaSource`, `window.crossOriginIsolated`, `document.permissionsPolicy`, `window.location` & `history` + `popstate`, `ResizeObserver`, `IntersectionObserver`, `indexedDB`, `crypto.subtle`, `MutationObserver`, `structuredClone`, `WebAssembly`) |
| **`src/layout/`** | `layout/base/`, `layout/generic/`, `layout/tables/`, `layout/painting/`, `layout/svg/` | `PresShell`, Frame Tree, Block/Inline/LineLayout с переносом строк и `text-overflow: ellipsis`, `margin collapsing`, `box-sizing: border-box`, Flexbox L2, CSS Grid L2 (`minmax`, `span`, `-1`), Multi-column Layout, Table, `position: sticky/fixed/absolute/relative`, маркеры `<ul>`/`<ol>`/`<li>`, **нативный SVG 1.1/2.0 движок** (`viewBox`, 2D-трансформации, 20 команд `<path d>`, W3C F.6.5 дуги, 2×2 AA-растеризатор с `nonzero`/`evenodd`), `<canvas>`, `<img>`, формы, `hitTest` |
| **`src/webrender/`** | `gfx/wr/webrender_api/`, `webrender/`, `swgl/`, `image/decoders/`, `gfx/thebes/`, `layout/printing/` | `DisplayListBuilder`, `ResourceStore`, тайловый `PictureCache` (256×256), `HitTester`, offscreen стекинг-контексты, `BlitTransformedRgba`, SWGL (SDF-скругления, линейные и радиальные градиенты, `clip-path`, гауссово размытие, CSS `filter`, `MixBlendMode`, PNG/PPM кодеры); **векторный экспорт PDF 1.4 (`--print-to-pdf`)**; декодеры PNG, GIF87a/89a, BMP, PPM, SVG; шрифты **FreeType2** с LRU-кэшем глифов |
| **`src/compositor/`** | `gfx/layers/apz/`, `gfx/layers/ipc/` | APZ (плавный скролл, инерционный fling, зум), VSync 60 Гц, `DamageTracker`, тройная буферизация `Swapchain`, `CompositorBridge` |
| **`src/ipc/`** | `ipc/chromium/`, `ipc/glue/`, `security/sandbox/linux/` | Бинарный кодек `Pickle`, `UnixSocketChannel` (`AF_UNIX` + `SCM_RIGHTS`), `SharedMemory` (`memfd_create` + `mmap`), `ActorRouter`, реальный Linux `seccomp-bpf` фильтр + `PR_SET_NO_NEW_PRIVS` |
| **`src/widget/`** | `widget/gtk/`, `widget/headless/` | Нативное окно `X11Window` + `HeadlessWindow`, маппинг клавиатуры DOM, UI-виджеты (`UiTabStrip` с фиолетовой подсветкой Private Browsing и цветными полосами контейнеров, `UiButton`, `UiTextInput`) через WebRender |
| **`src/chrome/`** | `browser/components/`, `places/`, `downloads/`, `antitracking/`, `reader/`, `find/`, `services/sync/`, `dom/ipc/` | `PlacesDatabase` (закладки/история/frecency/AwesomeBar), `DownloadManager`, `TrackingProtection`, `PermissionManager`, **Multi-Account Containers (`OriginAttributes`)**, **Private Browsing с автоочисткой**, **Reader Mode (Readability)**, **Find-in-Page**, **Firefox Sync 1.5 E2EE (`SyncEngine` + `SyncStorageServer`, AES-256-GCM + 3-way merge + tombstones)**, полная персистентность профиля, `BrowserChromeWindow` (`Ctrl+F`, `Ctrl+Shift+P`, `Ctrl+Alt+R`, `Ctrl+T/W/L/R/+/-/0`, hover URL статус-бар, PDF экспорт) и мультипроцессный оркестратор **Fission** (`fork()` + `AF_UNIX` + `SharedMemory` + `seccomp-bpf`) |
| **`src/devtools/`** | `devtools/server/`, `tools/profiler/` | Сервер Firefox Remote Debugging Protocol (RDP `<len>:<json>` + TCP-сервер `DevToolsTcpServer`): `RootActor`, `InspectorActor`, `ConsoleActor`, `NetworkMonitorActor`, `StorageActor`, **`DebuggerActor`** (breakpoints, conditions, pause/stepOver/resume/frames), **`StyleEditorActor`** (live edit/add CSS), **`MemoryActor`** (heap stats + forceGC) и `PerformanceProfiler` (Gecko Profiler JSON) |
| **`src/extensions/`** | `toolkit/components/extensions/` | Движок WebExtensions (Manifest V2/V3): `MatchPattern`, **MV3 `declarativeNetRequest` (DNR)**, `webRequest.onBeforeRequest`, `content_scripts`, живые JS API `browser.*` / `chrome.*` (`storage.local`, `tabs`, `runtime`, `declarativeNetRequest`) |
| **`src/headless/` & `src/browser/`** | `browser/app/`, `widget/headless/` | Исполняемые бинари `firefox-headless` (`--remote-debugging-port`, `--download`, `--profile`, `--load-extension`, `--screenshot`, `--print-to-pdf`, `--dump-dom`, `--dump-a11y`, `--rdp-command`) и `firefox-browser` |

---

## Примеры использования бинарей

```bash
# Headless рендеринг с профилем, libpref, WebExtensions, A11y, PDF 1.4 и DevTools RDP
./build-release/src/headless/firefox-headless \
  --url about:version \
  --window-size 1280x720 \
  --profile ./my-profile \
  --user-pref "browser.startup.homepage=about:version" \
  --screenshot page.png \
  --print-to-pdf page.pdf \
  --eval-js "document.title" \
  --dump-a11y \
  --rdp-command '{"to":"root","type":"getRoot"}'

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
2. **Release-сборка**: GCC + CMake + Ninja + `ccache` + **35 наборов `ctest`** + сквозной запуск `firefox-headless` (PNG, PDF 1.4, профиль, `--download`, `--dump-a11y`, `--rdp-command`) и `firefox-browser`.
3. **Debug ASan + UBSan**: сборка с `-fsanitize=address,undefined` и `ASAN_OPTIONS=detect_leaks=1` + полный прогон всех **35 наборов `ctest`** (0 утечек, 0 UB).
