#!/usr/bin/env python3
"""
Отчёт о состоянии перевода подсистем Firefox (ffcpp-draft) на C++20.
Подсчитывает реальные строки исходного кода, число файлов и тестов
по каждой подсистеме в сопоставлении с архитектурой апстрима.
"""

import os
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

UPSTREAM_MAP = {
    "platform": "mfbt/, third_party/rust/encoding_rs/, modules/libpref/, xpcom/threads/, intl/locale/",
    "network": "netwerk/base/, netwerk/protocol/http/, netwerk/cookie/, netwerk/dns/, netwerk/cache2/, neqo/",
    "security": "dom/security/ (CSP3, SRI, MixedContent), netwerk/protocol/http/CORS, dom/crypto/ (WebCrypto)",
    "storage": "dom/indexedDB/, dom/quota/QuotaManager, storage/",
    "media": "dom/media/wave/, dom/media/webaudio/ (FFT/Biquad/Graph), dom/media/mediasource/",
    "wasm": "js/src/wasm/ (WasmBinary, WasmValidate, WasmInstance, LinearMemory, call_indirect)",
    "style": "servo/components/style/, third_party/rust/cssparser/, third_party/rust/selectors/",
    "dom": "parser/html/, dom/base/, dom/html/ (Forms), dom/events/, dom/bindings/, dom/canvas/, accessible/",
    "js": "js/src/frontend/, js/src/vm/, js/src/gc/, js/src/builtin/, dom/fetch/, dom/url/",
    "layout": "layout/base/, layout/generic/, layout/tables/, layout/painting/",
    "webrender": "gfx/wr/webrender_api/, gfx/wr/webrender/, gfx/wr/swgl/, image/decoders/, gfx/thebes/FreeType2",
    "compositor": "gfx/layers/apz/, gfx/layers/ipc/, gfx/layers/wr/, gfx/thebes/",
    "ipc": "ipc/chromium/, ipc/glue/, security/sandbox/linux/",
    "widget": "widget/, widget/gtk/, widget/headless/",
    "chrome": "browser/components/, toolkit/components/places/, toolkit/components/antitracking/",
    "devtools": "devtools/server/ (RDP Inspector/Console/Network/Storage), tools/profiler/",
    "extensions": "toolkit/components/extensions/ (WebExtensions MV2/MV3, MatchPattern, webRequest)",
    "browser": "browser/app/, browser/base/content/",
    "headless": "widget/headless/, toolkit/components/CommandLine/",
}


def count_dir(directory: str) -> tuple[int, int, int]:
    files_cnt = 0
    total_lines = 0
    code_lines = 0
    if not os.path.isdir(directory):
        return 0, 0, 0
    for root, _, files in os.walk(directory):
        for fname in files:
            if not fname.endswith((".cpp", ".hpp", ".h", ".c", ".cc")):
                continue
            fpath = os.path.join(root, fname)
            files_cnt += 1
            with open(fpath, "r", encoding="utf-8", errors="replace") as fh:
                lines = fh.readlines()
            total_lines += len(lines)
            code_lines += sum(
                1 for l in lines if l.strip() and not l.strip().startswith("//")
            )
    return files_cnt, total_lines, code_lines


def main() -> int:
    src_dir = os.path.join(ROOT, "src")
    tests_dir = os.path.join(ROOT, "tests")

    print("=" * 92)
    print(f"{'Подсистема':<14} {'Файлы':>6} {'Всего строк':>12} {'Строк кода':>12}  Апстрим Firefox")
    print("-" * 92)

    sum_f = sum_t = sum_c = 0
    for sub in sorted(UPSTREAM_MAP.keys()):
        f_cnt, t_cnt, c_cnt = count_dir(os.path.join(src_dir, sub))
        sum_f += f_cnt
        sum_t += t_cnt
        sum_c += c_cnt
        print(f"{sub:<14} {f_cnt:>6} {t_cnt:>12} {c_cnt:>12}  {UPSTREAM_MAP[sub]}")

    tf, tt, tc = count_dir(tests_dir)
    print("-" * 92)
    print(f"{'ИТОГО src/':<14} {sum_f:>6} {sum_t:>12} {sum_c:>12}")
    print(f"{'tests/':<14} {tf:>6} {tt:>12} {tc:>12}")
    print(f"{'ВСЕГО':<14} {sum_f + tf:>6} {sum_t + tt:>12} {sum_c + tc:>12}")
    print("=" * 92)
    return 0


if __name__ == "__main__":
    sys.exit(main())
