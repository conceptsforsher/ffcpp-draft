#!/usr/bin/env python3
"""
Аудитор чистоты исходного кода ffcpp-draft.
Проверяет отсутствие комментариев-заполнителей, сгенерированных мусорных
структур (GenN, DomUtilN, PictureHelperN, DimensionParserN и т.п.) и пустых
заглушек. Завершается с кодом != 0 при обнаружении нарушений.
"""

import os
import re
import sys
from collections import Counter

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SRC_DIR = os.path.join(ROOT, "src")
TESTS_DIR = os.path.join(ROOT, "tests")

# Шаблоны явного генеративного мусора из исходного черновика
PAD_COMMENT_RE = re.compile(r"^\s*//\s*\[[a-zA-Z0-9_/-]+:L\d+\]\s*$")
FAKE_STRUCT_RE = re.compile(
    r"\bstruct\s+(?:Gen|DomUtil|DimensionParser|PictureHelper|PictureProcessor|"
    r"RendererHelper|RasterState|StyleUtil|WrUtil|BlockHelper|Dummy|S)\d+\b"
)
FAKE_SECTION_RE = re.compile(
    r"^\s*//\s*(?:=== .* -- block \d+ ===|=== DOM utility block \d+ ===|"
    r"═══ .* — Section \d+ ═══|═══ Rasterizer primitive \d+ ═══)\s*$"
)
STUB_MARKER_RE = re.compile(
    r"\b(?:NOT_IMPLEMENTED|UNIMPLEMENTED|TODO_STUB|FAKE_IMPL)\b"
)


def scan_file(path: str) -> list[str]:
    issues: list[str] = []
    rel = os.path.relpath(path, ROOT)
    try:
        with open(path, "r", encoding="utf-8", errors="replace") as fh:
            lines = fh.readlines()
    except OSError as exc:
        return [f"{rel}: cannot read file: {exc}"]

    pad_count = 0
    fake_structs: list[str] = []
    fake_sections = 0
    stub_lines: list[int] = []
    norm_lines = Counter()

    for idx, line in enumerate(lines, start=1):
        if PAD_COMMENT_RE.match(line):
            pad_count += 1
        m = FAKE_STRUCT_RE.search(line)
        if m:
            fake_structs.append(f"{m.group(0)}@L{idx}")
        if FAKE_SECTION_RE.match(line):
            fake_sections += 1
        if STUB_MARKER_RE.search(line):
            stub_lines.append(idx)

        stripped = line.strip()
        if len(stripped) >= 30 and not stripped.startswith(("//", "/*", "*", "#include")):
            # Нормализуем числа, чтобы выявлять копипасту вида Struct1/Struct2/Struct3
            norm = re.sub(r"\d+", "<N>", stripped)
            norm_lines[norm] += 1

    if pad_count > 0:
        issues.append(f"{rel}: обнаружено {pad_count} строк комментариев-заполнителей")
    if fake_structs:
        sample = ", ".join(fake_structs[:5])
        issues.append(
            f"{rel}: обнаружено {len(fake_structs)} фиктивных структур ({sample})"
        )
    if fake_sections > 0:
        issues.append(f"{rel}: обнаружено {fake_sections} сгенерированных секций-заглушек")
    if stub_lines:
        issues.append(f"{rel}: маркеры заглушек в строках {stub_lines[:10]}")

    # Проверка аномального дублирования (исключая подлинные статические таблицы данных)
    hex_table_re = re.compile(
        r"^(?:(?:0|<N>)x[0-9a-fA-F<N>]+|\{|[0-9a-fA-F<N>uU,\s}\[\]\-\"\'\.]+)+$"
    )
    for norm, cnt in norm_lines.most_common(3):
        if (
            cnt >= 80
            and not norm.startswith(("case ", "{PropertyId::", "return ", "CHECK("))
            and not hex_table_re.match(norm)
        ):
            issues.append(
                f"{rel}: подозрительное повторение ({cnt}x): {norm[:80]}"
            )

    return issues


def main() -> int:
    all_issues: list[str] = []
    total_files = 0
    total_lines = 0
    code_lines = 0

    for base in (SRC_DIR, TESTS_DIR):
        if not os.path.isdir(base):
            continue
        for root, dirs, files in sorted(os.walk(base)):
            dirs.sort()
            for fname in sorted(files):
                if not fname.endswith((".cpp", ".hpp", ".h", ".c", ".cc")):
                    continue
                fpath = os.path.join(root, fname)
                total_files += 1
                with open(fpath, "r", encoding="utf-8", errors="replace") as fh:
                    flines = fh.readlines()
                total_lines += len(flines)
                code_lines += sum(
                    1
                    for l in flines
                    if l.strip() and not l.strip().startswith("//")
                )
                all_issues.extend(scan_file(fpath))

    print(
        f"[audit_no_slop] Проверено файлов: {total_files}, "
        f"всего строк: {total_lines}, строк кода: {code_lines}"
    )

    if all_issues:
        print(f"[audit_no_slop] ПРОВАЛ — найдено проблем: {len(all_issues)}")
        for issue in all_issues[:60]:
            print(f"  - {issue}")
        if len(all_issues) > 60:
            print(f"  ... и ещё {len(all_issues) - 60} проблем")
        return 1

    print("[audit_no_slop] OK — заглушек и генеративного мусора не обнаружено.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
