#!/usr/bin/env python3
"""Merge per-binary `llvm-cov show --show-branches=count` outputs into one
canonical coverage.txt without LLVM's multi-object inline-header counter drops.

LLVM drops counters from later binaries whenever two objects compile the same
inline header function with different flags/mappings (e.g., `-DOCTULIP_USE_SHARED`
vs standalone, or `-mno-aes` fallback vs AES-NI). Running `llvm-cov show` once
per binary and unioning max line/branch hit counts preserves every executed path.
"""

from __future__ import annotations

import argparse
import re
import subprocess
import sys
from collections import defaultdict
from pathlib import Path

FILE_HEADER_RE = re.compile(r"^(/[^:\n]+):$")
LINE_RE = re.compile(r"^\s*(\d+)\|\s*([0-9.kMGT]+)?\|(.*)$")
BRANCH_RE = re.compile(
    r"^\s*\|\s*Branch \((\d+):(\d+)\):\s*\[True:\s*([0-9.kMGT]+|-),\s*False:\s*([0-9.kMGT]+|-)\]"
)
INST_SEP_RE = re.compile(r"^\s*------------------\s*$")
INST_PREFIX = "  |"

SUFFIX_MULT = {"k": 1_000, "M": 1_000_000, "G": 1_000_000_000, "T": 1_000_000_000_000}


def parse_count(raw: str) -> int:
    s = raw.strip()
    if not s or s == "-":
        return 0
    mult = SUFFIX_MULT.get(s[-1])
    if mult is not None:
        return int(round(float(s[:-1]) * mult))
    return int(s)


def format_count(n: int) -> str:
    return str(n)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--profdata", required=True)
    parser.add_argument("--repo-root", required=True)
    parser.add_argument("--output", required=True)
    parser.add_argument("--ignore-regex", default=r"(third_party|tests|build-sonar[^/]*)/")
    parser.add_argument(
        "--source-prefixes",
        default="include,c_api,protocol,supervisor,core,runtime,storage,ecs,simd,security",
    )
    parser.add_argument("--objects", nargs="+", required=True)
    args = parser.parse_args()

    repo_root = Path(args.repo_root).resolve()
    prefixes = tuple(f"{p.strip('/')}/" for p in args.source_prefixes.split(",") if p.strip())

    # Per file:
    #   src_lines[ln] = source text
    #   line_hits[ln] = max integer count across binaries (absent => uninstrumented)
    #   branches[(ln, col)] = (max_true, max_false)
    files_src: dict[str, dict[int, str]] = defaultdict(dict)
    files_hits: dict[str, dict[int, int]] = defaultdict(dict)
    files_branches: dict[str, dict[tuple[int, int], list[int]]] = defaultdict(dict)

    repo_prefix = str(repo_root).replace("\\", "/").rstrip("/") + "/"

    for obj in args.objects:
        # Discover which files exist in this binary so single-file outputs
        # (where `llvm-cov show` omits the `/abs/path:` header line) are never skipped.
        sum_proc = subprocess.run(
            [
                "llvm-cov",
                "export",
                "--summary-only",
                obj,
                f"-instr-profile={args.profdata}",
                f"-ignore-filename-regex={args.ignore_regex}",
            ],
            stdout=subprocess.PIPE,
            stderr=subprocess.DEVNULL,
            text=True,
            errors="replace",
            check=False,
        )
        matching_files: list[str] = []
        if sum_proc.returncode == 0 and sum_proc.stdout:
            jidx = sum_proc.stdout.find("{")
            if jidx >= 0:
                import json

                try:
                    sdata = json.loads(sum_proc.stdout[jidx:])
                    for fe in sdata.get("data", [{}])[0].get("files", []):
                        norm = fe.get("filename", "").replace("\\", "/")
                        if norm.startswith(repo_prefix):
                            rel = norm[len(repo_prefix) :]
                            if rel.startswith(prefixes) and rel != "security/license_manager.hpp":
                                matching_files.append(norm)
                except ValueError:
                    pass
        if not matching_files:
            continue

        for target_file in matching_files:
            proc = subprocess.run(
                [
                    "llvm-cov",
                    "show",
                    "--num-threads=1",
                    "--show-branches=count",
                    obj,
                    f"-instr-profile={args.profdata}",
                    "--",
                    target_file,
                ],
                stdout=subprocess.PIPE,
                stderr=subprocess.DEVNULL,
                text=True,
                errors="replace",
                check=False,
            )
            if proc.returncode != 0 or not proc.stdout:
                continue

            cur_file: str | None = target_file
            in_instantiation = False

            for raw_line in proc.stdout.splitlines():
                hm = FILE_HEADER_RE.match(raw_line)
                if hm:
                    norm = hm.group(1).replace("\\", "/")
                    cur_file = norm if norm == target_file else None
                    in_instantiation = False
                    continue

                if cur_file is None:
                    continue

                # Always union branch records (both top-level and inside instantiation blocks).
                bm = BRANCH_RE.match(raw_line)
                if bm:
                    bln = int(bm.group(1))
                    bcol = int(bm.group(2))
                    t_raw, f_raw = bm.group(3), bm.group(4)
                    if t_raw == "-" and f_raw == "-":
                        continue
                    t_val = parse_count(t_raw)
                    f_val = parse_count(f_raw)
                    bdict = files_branches[cur_file]
                    key = (bln, bcol)
                    prev = bdict.get(key)
                    if prev is None:
                        bdict[key] = [t_val, f_val]
                    else:
                        if t_val > prev[0]:
                            prev[0] = t_val
                        if f_val > prev[1]:
                            prev[1] = f_val
                    continue

                if raw_line.startswith(INST_PREFIX):
                    # Template/macro instantiation sub-block: skip source lines (already parsed at top level).
                    in_instantiation = True
                    continue

                if INST_SEP_RE.match(raw_line):
                    continue

                in_instantiation = False
                lm = LINE_RE.match(raw_line)
                if lm and not in_instantiation:
                    ln = int(lm.group(1))
                    cnt_raw = lm.group(2)
                    src = lm.group(3)
                    files_src[cur_file].setdefault(ln, src)
                    stripped = src.strip()
                    if (
                        cnt_raw is not None
                        and cnt_raw.strip() != ""
                        and stripped
                        and not stripped.startswith("//")
                    ):
                        val = parse_count(cnt_raw)
                        hdict = files_hits[cur_file]
                        prev = hdict.get(ln)
                        if prev is None or val > prev:
                            hdict[ln] = val

    out_path = Path(args.output)
    out_path.parent.mkdir(parents=True, exist_ok=True)

    tot_l = cov_l = tot_b = cov_b = 0
    per_file_rows: list[tuple[str, int, int, int, int]] = []

    with out_path.open("w", encoding="utf-8", newline="\n") as out:
        for abs_path in sorted(files_src.keys()):
            src_map = files_src[abs_path]
            hit_map = files_hits[abs_path]
            br_map = files_branches[abs_path]

            # Group branches by line number for deterministic output order.
            br_by_line: dict[int, list[tuple[int, int, int]]] = defaultdict(list)
            for (bln, bcol), (tv, fv) in br_map.items():
                br_by_line[bln].append((bcol, tv, fv))

            max_ln = max(src_map.keys())
            out.write(f"{abs_path}:\n")
            for ln in range(1, max_ln + 1):
                src = src_map.get(ln, "")
                if ln in hit_map:
                    cnt_str = format_count(hit_map[ln])
                else:
                    cnt_str = ""
                out.write(f"{ln:5d}|{cnt_str:>7s}|{src}\n")
                if ln in br_by_line:
                    out.write("  ------------------\n")
                    for bcol, tv, fv in sorted(br_by_line[ln]):
                        out.write(
                            f"  |  Branch ({ln}:{bcol}): [True: {tv}, False: {fv}]\n"
                        )
                    out.write("  ------------------\n")
            out.write("\n")

            fl_tot = len(hit_map)
            fl_cov = sum(1 for v in hit_map.values() if v > 0)
            fb_tot = len(br_map) * 2
            fb_cov = sum((1 if tv > 0 else 0) + (1 if fv > 0 else 0) for tv, fv in br_map.values())
            tot_l += fl_tot
            cov_l += fl_cov
            tot_b += fb_tot
            cov_b += fb_cov
            rel = abs_path[len(repo_prefix) :]
            per_file_rows.append((rel, fl_cov, fl_tot, fb_cov, fb_tot))

    lp = (100.0 * cov_l / tot_l) if tot_l else 100.0
    bp = (100.0 * cov_b / tot_b) if tot_b else 100.0
    cp = (100.0 * (cov_l + cov_b) / (tot_l + tot_b)) if (tot_l + tot_b) else 100.0

    print(
        f"MERGED UNION ({len(files_src)} files, {len(args.objects)} binaries):\n"
        f"  Lines:    {cov_l}/{tot_l} ({lp:.2f}%)  uncovered={tot_l - cov_l}\n"
        f"  Branches: {cov_b}/{tot_b} ({bp:.2f}%)  uncovered={tot_b - cov_b}\n"
        f"  Combined: {cp:.2f}%",
        file=sys.stderr,
    )
    under_95 = [
        r for r in per_file_rows
        if (r[2] and 100.0 * r[1] / r[2] < 95.0) or (r[4] and 100.0 * r[3] / r[4] < 95.0)
    ]
    under_95.sort(key=lambda r: -((r[2] - r[1]) + (r[4] - r[3])))
    if under_95:
        print("\nFiles < 95% (line or branch):", file=sys.stderr)
        for rel, lc, lt, bc, bt in under_95:
            flp = 100.0 * lc / lt if lt else 100.0
            fbp = 100.0 * bc / bt if bt else 100.0
            print(
                f"  {rel:42s} L:{lc:3d}/{lt:3d} ({flp:5.1f}%)  B:{bc:3d}/{bt:3d} ({fbp:5.1f}%)  "
                f"miss={(lt - lc) + (bt - bc)}",
                file=sys.stderr,
            )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
