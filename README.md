# Firefox-CPP (`ffcpp-draft`) — Настоящий перевод Mozilla Firefox на C++20

## Архитектура проекта

Полный перевод архитектуры и подсистем Mozilla Firefox (`mozilla-firefox/firefox`) на чистый современный C++20 без зависимостей от Rust, без заглушек и без сгенерированных заполнителей.

### Подсистемы и соответствие апстриму
- **`src/platform/`** — базовые примитивы (`mfbt/`), перевод `encoding_rs` (WHATWG Encoding Standard), система настроек (`modules/libpref/`), потоки/таймеры/очереди событий (`xpcom/threads/`), интернирование атомов, локали BCP-47 (`intl/locale/`).
- **`src/network/`** — сетевой стек Necko (`netwerk/`): `nsURLParsers`, `nsURLHelper`, `URLParams`, `nsStandardURL`, IDNA/Punycode, HTTP/1.1, HTTP/2 + HPACK, HTTP/3 + QUIC/QPACK (перевод `neqo`), TLS (OpenSSL), DNS + DoH/TRR, CookieService (RFC 6265 + SameSite), HTTP Cache2 (RFC 9111), WebSocket (RFC 6455), MIME.
- **`src/style/`** — CSS-движок Stylo (`servo/components/style/`, `cssparser`, `selectors`): токенизатор CSS Syntax L3, селекторы L4 (`:is`, `:where`, `:not`, `:has`, `:nth-child`), CSS Color 4, `calc()`/`min()`/`max()`/`clamp()`, `@media`/`@supports`/`@layer`/`@container`/`@keyframes`/`@font-face`, каскад, шортхэнды, CSS-переменные `--*`/`var()`, RuleTree, Stylist, Invalidation, StyleSharing, Animation.
- **`src/dom/`** — HTML5-парсер (`parser/html/`: конечный автомат токенизатора + TreeBuilder), DOM Core, Shadow DOM, модель событий (capture/target/bubble), HTML-элементы, `innerHTML`, `querySelector`/`querySelectorAll`, `MutationObserver`, `Range`, WebIDL API (`Window`, `Document`, `Location`, `History`, `Storage`, `Fetch`, `CanvasRenderingContext2D`).
- **`src/js/`** — встроенный движок JavaScript на чистом C++20 с архитектурой SpiderMonkey (`js/src/`): лексер, AST-парсер, генератор байткода, стековая VM, Mark-Sweep GC, Shape/прототипы, замыкания, Promise/Microtasks, встроенные объекты (Object/Array/String/Number/Math/JSON/RegExp/Map/Set/TypedArray) и живые DOM-биндинги.
- **`src/layout/`** — раскладка Gecko (`layout/`): `PresShell`, дерево фреймов (`nsIFrame`), Block/Inline/LineLayout, Float, Flexbox, Grid, Table, Positioned/Stacking Contexts, построение Display List и Hit-Testing.
- **`src/webrender/`** — перевод WebRender и программного растеризатора SWGL (`gfx/wr/`): `DisplayListBuilder`, `SpatialTree`, `ClipStore`, `SceneBuilder`, `PrimStore`, `PictureCache`, `FrameBuilder`, батчинг, текстурный и глифовый атласы, SWGL (антиалиасинг SDF, скругления, градиенты, тени с Гауссовым размытием, режимы смешивания, границы, экспорт PNG/PPM).
- **`src/compositor/`** — композитор и APZ (`gfx/layers/apz/`, `gfx/layers/ipc/`): плавный скролл, инерция, зум, VSync, отслеживание грязных областей (damage tracking), буферы кадров.
- **`src/ipc/`** — межпроцессное взаимодействие и песочница (`ipc/chromium/`, `ipc/glue/`, `security/sandbox/linux/`): сериализация Pickle, Unix-сокеты с передачей дескрипторов `SCM_RIGHTS`, `SharedMemory` (`memfd_create`), акторы `PContent`/`PBrowser`/`PGPU`/`PSocket`, Linux seccomp-bpf и пространства имён.
- **`src/widget/`** — подсистема окон и виджетов (`widget/`): бэкенды X11 и Headless, раскладки, буфер обмена, маппинг клавиш DOM, текстовый ввод, SWGL Painter.
- **`src/chrome/`** — интерфейс браузера Firefox (`browser/components/`, `toolkit/components/places/`, `devtools/server/`): `TabBrowser`, `SessionStore`, `Urlbar`/AwesomeBar (frecency), `Places` (закладки/история), `DownloadManager`, `FindBar`, `PermissionManager`, `DevTools` и встроенные страницы `about:*`.
- **`src/headless/` и `src/browser/`** — исполняемые файлы `firefox-headless` и `firefox-browser`.

## Сборка и верификация в CI

Все сборки и тесты выполняются автоматически в GitHub Actions (`.github/workflows/build.yml`):
1. **Аудит чистоты кода**: `python3 scripts/audit_no_slop.py` и `python3 scripts/parity_report.py`.
2. **Release-сборка**: GCC + CMake + Ninja + `ccache` + полный прогон `ctest`.
3. **Debug ASan + UBSan**: сборка с `-fsanitize=address,undefined` и проверка отсутствия утечек памяти и UB.
