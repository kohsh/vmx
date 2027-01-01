#!/usr/bin/env python3
"""Unit tests for the coverage report's helpers (.github/scripts/coverage_report.py),
run by the Coverage workflow before it uses them: Windows (OpenCppCoverage) and gcovr paths
become repository-relative, files outside the included folders are dropped,
and the placeholder page is written."""

from __future__ import annotations

import contextlib
import io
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


def summary_json(
    line_pct: float,
    func_pct: float,
    branch_pct: float,
    files: list[tuple[str, int, int, float]],
    line_covered: int | None = None,
    line_total: int | None = None,
) -> dict[str, object]:
    """A minimal gcovr --json-summary payload."""
    cov = sum(c for _, c, _, _ in files) if line_covered is None else line_covered
    tot = sum(t for _, _, t, _ in files) if line_total is None else line_total
    return {
        "line_percent": line_pct,
        "function_percent": func_pct,
        "branch_percent": branch_pct,
        "line_covered": cov,
        "line_total": tot,
        "files": [
            {"filename": name, "line_covered": c, "line_total": t, "line_percent": pct}
            for name, c, t, pct in files
        ],
    }


class CompareTest(unittest.TestCase):
    def run_compare(
        self,
        current: dict[str, object],
        previous: dict[str, object] | None = None,
        markdown: bool = False,
        pass_missing_path: bool = False,
    ) -> tuple[int, str, str]:
        with tempfile.TemporaryDirectory() as tmp:
            cur_path = Path(tmp) / "current.json"
            cur_path.write_text(json.dumps(current), encoding="utf-8")
            args = ["compare", str(cur_path)]
            if previous is not None:
                prev_path = Path(tmp) / "previous.json"
                prev_path.write_text(json.dumps(previous), encoding="utf-8")
                args.append(str(prev_path))
            elif pass_missing_path:
                args.append(str(Path(tmp) / "missing.json"))
            if markdown:
                args.append("--markdown")
            out, err = io.StringIO(), io.StringIO()
            with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
                rc = coverage_report.main(args)
            return rc, out.getvalue(), err.getvalue()

    def test_totals_change_plain_and_markdown(self) -> None:
        prev = summary_json(57.2, 81.3, 43.3, [("src/a.cpp", 57, 100, 57.0)])
        cur = summary_json(58.4, 81.5, 42.8, [("src/a.cpp", 58, 100, 58.0)])

        rc, out, err = self.run_compare(cur, prev)
        self.assertEqual(rc, 0)
        self.assertEqual(err, "")
        self.assertIn("57.2% (57/100) -> 58.4% (58/100) (+1.2 pp)", out)
        self.assertIn("81.3% -> 81.5% (+0.2 pp)", out)
        self.assertIn("43.3% -> 42.8% (-0.5 pp)", out)

        rc, md, err = self.run_compare(cur, prev, markdown=True)
        self.assertEqual(rc, 0)
        self.assertEqual(err, "")
        self.assertIn("### Change since last week", md)
        self.assertIn("| Lines | 57.2% (57/100) | 58.4% (58/100) | +1.2 pp |", md)
        self.assertIn("| Functions | 81.3% | 81.5% | +0.2 pp |", md)
        self.assertIn("| Branches | 43.3% | 42.8% | -0.5 pp |", md)

    def test_file_drop_over_two_points_listed_and_under_not_listed(self) -> None:
        prev = summary_json(
            70.0,
            80.0,
            50.0,
            [
                ("src/big_drop.cpp", 80, 100, 80.0),
                ("src/exact_two.cpp", 70, 100, 70.0),
                ("src/small_drop.cpp", 60, 100, 60.0),
                ("src/bigger_drop.cpp", 90, 100, 90.0),
            ],
        )
        cur = summary_json(
            69.5,
            80.0,
            50.0,
            [
                ("src/big_drop.cpp", 77, 100, 77.5),
                ("src/exact_two.cpp", 68, 100, 68.0),
                ("src/small_drop.cpp", 58, 100, 58.1),
                ("src/bigger_drop.cpp", 85, 100, 85.0),
            ],
        )
        rc, md, err = self.run_compare(cur, prev, markdown=True)
        self.assertEqual(rc, 0)
        self.assertEqual(err, "")
        drop_section = md.split("### Files down more than 2 points")[1].split("### Most missed lines")[0]
        self.assertIn("`src/bigger_drop.cpp` | 90.0% | 85.0% | -5.0 pp", drop_section)
        self.assertIn("`src/big_drop.cpp` | 80.0% | 77.5% | -2.5 pp", drop_section)
        self.assertLess(drop_section.index("src/bigger_drop.cpp"), drop_section.index("src/big_drop.cpp"))
        self.assertNotIn("src/exact_two.cpp", drop_section)
        self.assertNotIn("src/small_drop.cpp", drop_section)

    def test_top_ten_missed_lines_order(self) -> None:
        files = [(f"src/f{i:02d}.cpp", 100 - i * 5, 100, float(100 - i * 5)) for i in range(1, 13)]
        files.append(("src/full.cpp", 50, 50, 100.0))
        cur = summary_json(50.0, 50.0, 50.0, files)

        rc, out, err = self.run_compare(cur, pass_missing_path=True)
        self.assertEqual(rc, 0)
        self.assertEqual(err, "")
        missed_lines = [line.strip() for line in out.splitlines() if "src/f" in line]
        self.assertEqual(len(missed_lines), 10)
        # f12 has 60 missed, f11 has 55, ..., f03 has 15; f02 (10) and f01 (5) are cut off.
        self.assertTrue(missed_lines[0].startswith("60  src/f12.cpp"))
        self.assertTrue(missed_lines[-1].startswith("15  src/f03.cpp"))
        self.assertNotIn("src/f02.cpp", out)
        self.assertNotIn("src/f01.cpp", out)
        self.assertNotIn("src/full.cpp", out)

    def test_missing_previous_prints_only_top_ten(self) -> None:
        cur = summary_json(60.0, 70.0, 40.0, [("src/a.cpp", 60, 100, 60.0)])

        for pass_missing in (True, False):
            rc, md, err = self.run_compare(cur, previous=None, markdown=True, pass_missing_path=pass_missing)
            self.assertEqual(rc, 0)
            self.assertEqual(err, "")
            self.assertNotIn("Change since last week", md)
            self.assertNotIn("Files down more than 2 points", md)
            self.assertIn("### Most missed lines", md)
            self.assertIn("| `src/a.cpp` | 40 | 60/100 | 60.0% |", md)

    def test_warning_when_total_lines_fall_over_one_point(self) -> None:
        prev = summary_json(60.0, 80.0, 50.0, [("src/a.cpp", 60, 100, 60.0)])
        cur_warn = summary_json(58.9, 80.0, 50.0, [("src/a.cpp", 59, 100, 58.9)])
        cur_exact = summary_json(59.0, 80.0, 50.0, [("src/a.cpp", 59, 100, 59.0)])

        rc, out, err = self.run_compare(cur_warn, prev, markdown=True)
        self.assertEqual(rc, 0)
        self.assertNotIn("::warning::", out)
        self.assertTrue(err.startswith("::warning::"))
        self.assertIn("1.1 points", err)

        rc, _, err = self.run_compare(cur_exact, prev, markdown=True)
        self.assertEqual(rc, 0)
        self.assertEqual(err, "")


if __name__ == "__main__":
    unittest.main()
