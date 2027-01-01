#!/usr/bin/env python3
"""Helpers for the weekly coverage report (.github/workflows/coverage.yml).

gcovr writes each platform's results with paths relative to the repository and
merges them into one HTML report. Two things it needs help with:

  relative   OpenCppCoverage (Windows) writes Cobertura XML with absolute paths
             (D:\\a\\repo\\repo\\src\\x.cpp) and covers every file a module
             touched. This rewrites each path relative to the checkout, with
             forward slashes, and keeps only the files under --include. With
             --code-lines (gcovr JSON from the other platforms), a file those
             measured keeps only the lines they count as code: MSVC also counts
             braces and declarations, which would show as missed lines.

  placeholder
             Writes the page the docs site serves at coverage/ until the first
             report exists.

  compare    Compares a gcovr --json-summary against the previous run's: prints
             the totals' change, files whose line coverage fell by more than 2
             points, and the ten files with the most missed lines. Emits a
             GitHub Actions ::warning:: line on stderr if total line coverage
             fell by more than 1 point.

  python3 .github/scripts/coverage_report.py relative IN.xml OUT.xml --root DIR --include src/ [--exclude P] [--source DIR]
                                               [--code-lines JSON ...]
  python3 .github/scripts/coverage_report.py placeholder DIR
  python3 .github/scripts/coverage_report.py compare CURRENT.json [PREVIOUS.json] [--markdown]
"""
from __future__ import annotations

import argparse
import html
import json
import re
import sys
import xml.etree.ElementTree as ET
from dataclasses import dataclass
from pathlib import Path


def relative_to(path: str, root: str) -> str | None:
    """@p path relative to @p root, with forward slashes, or None when it lies
    outside it. Paths with a drive letter compare without regard to case."""
    full = path.replace("\\", "/")
    base = root.replace("\\", "/").rstrip("/")
    windows = len(base) > 1 and base[1] == ":"
    if (full.lower() if windows else full).startswith((base.lower() if windows else base) + "/"):
        return full[len(base) + 1:]
    return None


def resolve(name: str, sources: list[str], root: str) -> str | None:
    """A Cobertura filename, relative to @p root. The name may be absolute, or
    relative to one of the report's sources (OpenCppCoverage: the drive, "D:").
    A relative name no source places is taken as relative to the root."""
    candidates = [name] + [s.rstrip("/\\") + "/" + name.lstrip("/\\") for s in sources if s.strip(".")]
    for candidate in candidates:
        rel = relative_to(candidate, root)
        if rel is not None:
            return rel
    absolute = name.startswith(("/", "\\")) or (len(name) > 1 and name[1] == ":")
    return None if absolute else name.replace("\\", "/")


def keep(rel: str, include: list[str], exclude: list[str]) -> bool:
    """Whether a repository-relative path is one the report covers: @p include
    and @p exclude are regular expressions matched from the path's start, as
    gcovr's --filter and --exclude are (``src/``, ``src/.*/tests/``)."""
    return any(re.match(p, rel) for p in include) and not any(re.match(p, rel) for p in exclude)


def code_lines(tracefiles: list[Path]) -> dict[str, set[int]]:
    """The lines gcov counts as code in each file of gcovr JSON tracefiles."""
    lines: dict[str, set[int]] = {}
    for tracefile in tracefiles:
        for entry in json.loads(tracefile.read_text(encoding="utf-8"))["files"]:
            known = lines.setdefault(entry["file"], set())
            known.update(ln["line_number"] for ln in entry["lines"] if not ln.get("gcovr/noncode"))
    return lines


def make_relative(
    src: Path,
    dst: Path,
    root: str,
    include: list[str],
    exclude: list[str],
    source_dir: str = ".",
    code: dict[str, set[int]] | None = None,
) -> int:
    """Rewrites a Cobertura file's paths relative to @p root, and its source
    directory to @p source_dir; returns how many files it kept. A file in
    @p code keeps only the lines listed there."""
    tree = ET.parse(src)
    top = tree.getroot()
    sources = [s.text or "" for s in top.iter("source")]
    kept = 0
    for packages in top.iter("packages"):
        for package in list(packages):
            classes = package.find("classes")
            for cls in list(classes if classes is not None else []):
                rel = resolve(cls.get("filename", ""), sources, root)
                if rel is None or not keep(rel, include, exclude):
                    classes.remove(cls)
                    continue
                cls.set("filename", rel)
                if code is not None and rel in code:
                    for holder in cls.iter("lines"):
                        for line in list(holder):
                            if int(line.get("number", "0")) not in code[rel]:
                                holder.remove(line)
                kept += 1
            if classes is None or len(classes) == 0:
                packages.remove(package)
    for holder in top.iter("sources"):
        for source in list(holder):
            holder.remove(source)
        ET.SubElement(holder, "source").text = source_dir
    tree.write(dst, encoding="utf-8", xml_declaration=True)
    return kept


PLACEHOLDER = """<!DOCTYPE html>
<html lang="en"><head><meta charset="utf-8"><title>{title}</title>
<style>body{{font-family:system-ui,sans-serif;max-width:40rem;margin:4rem auto;padding:0 1rem;line-height:1.5}}</style>
</head><body><h1>{title}</h1>
<p>No report yet. The Coverage workflow measures the host tests once a week, and
on demand; its first run puts the report here.</p>
<p><a href="../index.html">Back to the documentation</a></p></body></html>
"""


@dataclass(frozen=True)
class MetricChange:
    """Change in one summary metric between two coverage runs."""

    name: str
    previous: float | None
    current: float | None
    previous_detail: str = ""
    current_detail: str = ""

    @property
    def delta(self) -> float | None:
        if self.previous is None or self.current is None:
            return None
        return self.current - self.previous


@dataclass(frozen=True)
class FileDrop:
    """A file whose line coverage fell past the threshold."""

    filename: str
    previous: float
    current: float
    delta: float


@dataclass(frozen=True)
class MissedFile:
    """A file ranked by its number of uncovered lines."""

    filename: str
    missed: int
    covered: int
    total: int
    percent: float | None


@dataclass(frozen=True)
class Comparison:
    """Result of comparing the current summary against an optional previous one."""

    metrics: list[MetricChange] | None
    drops: list[FileDrop]
    most_missed: list[MissedFile]
    warning: str | None


def _fmt_pct(value: float | None, detail: str = "") -> str:
    if value is None:
        return "n/a"
    text = f"{value:.1f}%"
    return f"{text} ({detail})" if detail else text


def _fmt_delta(delta: float | None) -> str:
    if delta is None:
        return "n/a"
    return f"{delta:+.1f} pp"


def compare_summaries(current: dict[str, object], previous: dict[str, object] | None) -> Comparison:
    """Compares gcovr --json-summary @p current against @p previous (or None on
    the first run). Lists files whose line percent fell by more than 2 points,
    the ten files with the most missed lines, and a warning message when total
    line percent fell by more than 1 point."""
    cur_files = current.get("files", [])
    most_missed: list[MissedFile] = []
    for entry in cur_files:
        total = int(entry["line_total"])
        covered = int(entry["line_covered"])
        missed = total - covered
        if missed > 0:
            pct = entry.get("line_percent")
            most_missed.append(
                MissedFile(
                    filename=str(entry["filename"]),
                    missed=missed,
                    covered=covered,
                    total=total,
                    percent=float(pct) if pct is not None else None,
                )
            )
    most_missed.sort(key=lambda item: (-item.missed, item.filename))
    most_missed = most_missed[:10]

    if previous is None:
        return Comparison(metrics=None, drops=[], most_missed=most_missed, warning=None)

    def _opt_float(data: dict[str, object], key: str) -> float | None:
        val = data.get(key)
        return float(val) if val is not None else None

    cur_line = _opt_float(current, "line_percent")
    prev_line = _opt_float(previous, "line_percent")
    metrics = [
        MetricChange(
            "Lines",
            prev_line,
            cur_line,
            f"{int(previous['line_covered'])}/{int(previous['line_total'])}",
            f"{int(current['line_covered'])}/{int(current['line_total'])}",
        ),
        MetricChange("Functions", _opt_float(previous, "function_percent"), _opt_float(current, "function_percent")),
        MetricChange("Branches", _opt_float(previous, "branch_percent"), _opt_float(current, "branch_percent")),
    ]

    prev_by_name = {
        str(entry["filename"]): float(entry["line_percent"])
        for entry in previous.get("files", [])
        if entry.get("line_percent") is not None
    }
    drops: list[FileDrop] = []
    for entry in cur_files:
        name = str(entry["filename"])
        pct = entry.get("line_percent")
        if pct is None or name not in prev_by_name:
            continue
        cur_pct = float(pct)
        prev_pct = prev_by_name[name]
        delta = cur_pct - prev_pct
        if round(delta, 6) < -2.0:
            drops.append(FileDrop(filename=name, previous=prev_pct, current=cur_pct, delta=delta))
    drops.sort(key=lambda item: (item.delta, item.filename))

    warning: str | None = None
    if cur_line is not None and prev_line is not None:
        line_delta = cur_line - prev_line
        if round(line_delta, 6) < -1.0:
            warning = f"Line coverage fell by {-line_delta:.1f} points ({prev_line:.1f}% -> {cur_line:.1f}%)"

    return Comparison(metrics=metrics, drops=drops, most_missed=most_missed, warning=warning)


def format_comparison(comp: Comparison, markdown: bool = False) -> str:
    """Formats a @p comp result as plain text or GitHub-flavoured Markdown."""
    sections: list[str] = []
    if markdown:
        if comp.metrics is not None:
            lines = [
                "### Change since last week",
                "",
                "| Metric | Previous | Current | Change |",
                "| :--- | ---: | ---: | ---: |",
            ]
            for m in comp.metrics:
                lines.append(
                    f"| {m.name} | {_fmt_pct(m.previous, m.previous_detail)} "
                    f"| {_fmt_pct(m.current, m.current_detail)} | {_fmt_delta(m.delta)} |"
                )
            sections.append("\n".join(lines))

            drop_lines = ["### Files down more than 2 points", ""]
            if comp.drops:
                drop_lines.extend([
                    "| File | Previous | Current | Change |",
                    "| :--- | ---: | ---: | ---: |",
                ])
                for d in comp.drops:
                    drop_lines.append(
                        f"| `{d.filename}` | {d.previous:.1f}% | {d.current:.1f}% | {d.delta:+.1f} pp |"
                    )
            else:
                drop_lines.append("No files fell by more than 2 points.")
            sections.append("\n".join(drop_lines))

        missed_lines = ["### Most missed lines", ""]
        if comp.most_missed:
            missed_lines.extend([
                "| File | Missed | Covered | Lines |",
                "| :--- | ---: | ---: | ---: |",
            ])
            for item in comp.most_missed:
                missed_lines.append(
                    f"| `{item.filename}` | {item.missed} | {item.covered}/{item.total} | {_fmt_pct(item.percent)} |"
                )
        else:
            missed_lines.append("No missed lines.")
        sections.append("\n".join(missed_lines))
        return "\n\n".join(sections)

    if comp.metrics is not None:
        lines = ["Change since last week:"]
        for m in comp.metrics:
            lines.append(
                f"  {m.name + ':':10s} {_fmt_pct(m.previous, m.previous_detail)} -> "
                f"{_fmt_pct(m.current, m.current_detail)} ({_fmt_delta(m.delta)})"
            )
        sections.append("\n".join(lines))

        drop_lines = ["Files down more than 2 points:"]
        if comp.drops:
            for d in comp.drops:
                drop_lines.append(f"  {d.filename}: {d.previous:.1f}% -> {d.current:.1f}% ({d.delta:+.1f} pp)")
        else:
            drop_lines.append("  None.")
        sections.append("\n".join(drop_lines))

    missed_lines = ["Most missed lines:"]
    if comp.most_missed:
        for item in comp.most_missed:
            missed_lines.append(
                f"  {item.missed:4d}  {item.filename} ({item.covered}/{item.total}, {_fmt_pct(item.percent)})"
            )
    else:
        missed_lines.append("  None.")
    sections.append("\n".join(missed_lines))
    return "\n\n".join(sections)


def main(argv: list[str]) -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = parser.add_subparsers(dest="command", required=True)
    rel = sub.add_parser("relative", help="make a Cobertura file's paths repository-relative")
    rel.add_argument("input", type=Path)
    rel.add_argument("output", type=Path)
    rel.add_argument("--root", required=True, help="the checkout the paths are under")
    rel.add_argument("--include", action="append", required=True, help="keep paths this regular expression matches from their start")
    rel.add_argument("--exclude", action="append", default=[], help="drop paths this regular expression matches from their start")
    rel.add_argument(
        "--source", default=".", help="the source directory to record (gcovr joins it to each path: give the checkout's)"
    )
    rel.add_argument(
        "--code-lines",
        action="append",
        default=[],
        type=Path,
        help="gcovr JSON: a file it measured keeps only the lines it counts as code",
    )
    ph = sub.add_parser("placeholder", help="write the page shown before the first report")
    ph.add_argument("directory", type=Path)
    ph.add_argument("--title", default="Code coverage")
    cmp_cmd = sub.add_parser("compare", help="compare a gcovr --json-summary against the previous run's")
    cmp_cmd.add_argument("current", type=Path)
    cmp_cmd.add_argument("previous", type=Path, nargs="?", default=None)
    cmp_cmd.add_argument("--markdown", action="store_true", help="format as GitHub-flavoured Markdown")
    args = parser.parse_args(argv)

    if args.command == "relative":
        code = code_lines(args.code_lines) if args.code_lines else None
        kept = make_relative(args.input, args.output, args.root, args.include, args.exclude, args.source, code)
        print(f"{args.output}: {kept} files")
        if kept == 0:
            print("error: no file is under the included paths", file=sys.stderr)
            return 1
        return 0
    if args.command == "compare":
        current = json.loads(args.current.read_text(encoding="utf-8"))
        previous = (
            json.loads(args.previous.read_text(encoding="utf-8"))
            if args.previous is not None and args.previous.is_file()
            else None
        )
        comp = compare_summaries(current, previous)
        print(format_comparison(comp, markdown=args.markdown))
        if comp.warning is not None:
            print(f"::warning::{comp.warning}", file=sys.stderr)
        return 0
    args.directory.mkdir(parents=True, exist_ok=True)
    (args.directory / "index.html").write_text(PLACEHOLDER.format(title=html.escape(args.title)), encoding="utf-8")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
