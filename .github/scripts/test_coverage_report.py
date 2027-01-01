#!/usr/bin/env python3
"""Unit tests for the coverage report's helpers (.github/scripts/coverage_report.py),
run by the Coverage workflow before it uses them: Windows (OpenCppCoverage) and gcovr paths
become repository-relative, files outside the included folders are dropped,
and the placeholder page is written."""

from __future__ import annotations

import json
import sys
import tempfile
import unittest
import xml.etree.ElementTree as ET
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]  # .github/scripts/ -> the repository
sys.path.insert(0, str(REPO / ".github" / "scripts"))
import coverage_report  # noqa: E402


def cobertura(sources: list[str], filenames: list[str]) -> str:
    """A minimal Cobertura report with one covered line per file."""
    classes = "".join(
        f'<class name="c{i}" filename="{f}"><lines><line number="1" hits="1"/></lines></class>'
        for i, f in enumerate(filenames)
    )
    src = "".join(f"<source>{s}</source>" for s in sources)
    return (
        f'<?xml version="1.0"?><coverage><sources>{src}</sources>'
        f'<packages><package name="p"><classes>{classes}</classes></package></packages></coverage>'
    )


class RelativeToTest(unittest.TestCase):
    def test_windows_paths_ignore_case_and_slashes(self) -> None:
        self.assertEqual(
            coverage_report.relative_to(r"d:\A\Repo\src\x.cpp", "D:/a/repo"),
            "src/x.cpp",
        )

    def test_posix_paths_are_case_sensitive(self) -> None:
        self.assertEqual(coverage_report.relative_to("/w/repo/src/x.cpp", "/w/repo/"), "src/x.cpp")
        self.assertIsNone(coverage_report.relative_to("/w/Repo/src/x.cpp", "/w/repo"))

    def test_a_sibling_folder_is_outside(self) -> None:
        self.assertIsNone(coverage_report.relative_to("/w/repo2/src/x.cpp", "/w/repo"))


class MakeRelativeTest(unittest.TestCase):
    def rewrite(self, xml: str, root: str, **kwargs: object) -> tuple[int, list[str], list[str]]:
        with tempfile.TemporaryDirectory() as tmp:
            src, dst = Path(tmp) / "in.xml", Path(tmp) / "out.xml"
            src.write_text(xml, encoding="utf-8")
            kept = coverage_report.make_relative(
                src, dst, root, kwargs.get("include", ["src/"]), kwargs.get("exclude", []), kwargs.get("source", ".")
            )
            top = ET.parse(dst).getroot()
            return kept, [c.get("filename") for c in top.iter("class")], [s.text for s in top.iter("source")]

    def test_open_cpp_coverage_drive_and_path(self) -> None:
        xml = cobertura(
            ["D:"],
            [r"\a\repo\repo\src\server\Options.cpp", r"\a\repo\repo\build\_deps\gtest.cc", r"\Program Files\MSVC\vector"],
        )
        kept, files, sources = self.rewrite(xml, r"D:\a\repo\repo", source="/home/runner/work/repo/repo")
        self.assertEqual(kept, 1)
        self.assertEqual(files, ["src/server/Options.cpp"])
        self.assertEqual(sources, ["/home/runner/work/repo/repo"])

    def test_gcovr_relative_names(self) -> None:
        kept, files, _ = self.rewrite(cobertura(["/w/repo"], ["src/a.c", "tests/t.c"]), "/elsewhere")
        self.assertEqual((kept, files), (1, ["src/a.c"]))

    def test_excludes(self) -> None:
        xml = cobertura(["."], ["src/a.c", "src/web_client/b.c"])
        kept, files, _ = self.rewrite(xml, "/w", exclude=["src/web_client/"])
        self.assertEqual((kept, files), (1, ["src/a.c"]))


    def test_patterns_are_regular_expressions_from_the_start(self) -> None:
        xml = cobertura(["."], ["src/a.c", "src/drv/tests/t.c", "lib/src/b.c"])
        kept, files, _ = self.rewrite(xml, "/w", exclude=["src/.*/tests/"])
        self.assertEqual((kept, files), (1, ["src/a.c"]))

    def test_code_lines_drop_what_gcov_does_not_count(self) -> None:
        xml = (
            '<?xml version="1.0"?><coverage><sources><source>.</source></sources><packages><package name="p"><classes>'
            '<class name="a" filename="src/a.h"><lines><line number="3" hits="0"/><line number="4" hits="2"/>'
            '<line number="9" hits="0"/></lines></class>'
            '<class name="b" filename="src/b_windows.cpp"><lines><line number="1" hits="0"/></lines></class>'
            "</classes></package></packages></coverage>"
        )
        code = {"src/a.h": {4, 9}}
        with tempfile.TemporaryDirectory() as tmp:
            src, dst = Path(tmp) / "in.xml", Path(tmp) / "out.xml"
            src.write_text(xml, encoding="utf-8")
            coverage_report.make_relative(src, dst, "/w", ["src/"], [], ".", code)
            lines = {
                c.get("filename"): [int(ln.get("number")) for ln in c.iter("line")]
                for c in ET.parse(dst).getroot().iter("class")
            }
        self.assertEqual(lines, {"src/a.h": [4, 9], "src/b_windows.cpp": [1]})

    def test_code_lines_read_gcovr_json(self) -> None:
        trace = {"files": [{"file": "src/a.c", "lines": [
            {"line_number": 2, "count": 1}, {"line_number": 5, "count": 0, "gcovr/noncode": True}]}]}
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "t.json"
            path.write_text(json.dumps(trace), encoding="utf-8")
            self.assertEqual(coverage_report.code_lines([path, path]), {"src/a.c": {2}})

class CommandLineTest(unittest.TestCase):
    def test_nothing_kept_is_an_error(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / "in.xml"
            src.write_text(cobertura(["."], ["tests/t.c"]), encoding="utf-8")
            args = ["relative", str(src), str(Path(tmp) / "out.xml"), "--root", tmp, "--include", "src/"]
            self.assertEqual(coverage_report.main(args), 1)

    def test_placeholder(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            self.assertEqual(coverage_report.main(["placeholder", tmp, "--title", "A & B"]), 0)
            page = (Path(tmp) / "index.html").read_text(encoding="utf-8")
            self.assertIn("A &amp; B", page)
            self.assertIn("No report yet", page)


if __name__ == "__main__":
    unittest.main()
