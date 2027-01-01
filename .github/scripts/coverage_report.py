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

  python3 .github/scripts/coverage_report.py relative IN.xml OUT.xml --root DIR --include src/ [--exclude P] [--source DIR]
                                               [--code-lines JSON ...]
  python3 .github/scripts/coverage_report.py placeholder DIR
"""
from __future__ import annotations

import argparse
import html
import json
import re
import sys
import xml.etree.ElementTree as ET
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
    args = parser.parse_args(argv)

    if args.command == "relative":
        code = code_lines(args.code_lines) if args.code_lines else None
        kept = make_relative(args.input, args.output, args.root, args.include, args.exclude, args.source, code)
        print(f"{args.output}: {kept} files")
        if kept == 0:
            print("error: no file is under the included paths", file=sys.stderr)
            return 1
        return 0
    args.directory.mkdir(parents=True, exist_ok=True)
    (args.directory / "index.html").write_text(PLACEHOLDER.format(title=html.escape(args.title)), encoding="utf-8")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
