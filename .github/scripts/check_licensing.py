#!/usr/bin/env python3
"""Verify licensing files, Doxygen theme MIT notice, and vmx-src.zip contents."""

from __future__ import annotations

import argparse
from pathlib import Path
import sys
import zipfile


ALLOWED_ZIP_EXACT = {"CMakeLists.txt", "LICENSE"}
ALLOWED_ZIP_PREFIXES = ("include/", "src/", "cmake/")


def fail(msg: str) -> None:
    print(f"ERROR: {msg}", file=sys.stderr)
    sys.exit(1)


def check_repo_files(repo: Path) -> str:
    for rel in ("LICENSE", "THIRD_PARTY_NOTICES.md", "docs/theme/LICENSE"):
        p = repo / rel
        if not p.is_file() or p.stat().st_size == 0:
            fail(f"Missing or empty required license file: {rel}")

    notices = (repo / "THIRD_PARTY_NOTICES.md").read_text(encoding="utf-8")
    for needle in ("doxygen-awesome-css", "FTXUI", "CLI11", "{fmt}", "GoogleTest", "libpulse"):
        if needle not in notices:
            fail(f"THIRD_PARTY_NOTICES.md does not mention {needle}")

    return (repo / "docs/theme/LICENSE").read_text(encoding="utf-8").strip()


def check_docs(docs_dir: Path, theme_license_text: str) -> None:
    for site_name, site_dir in (("public", docs_dir), ("internal", docs_dir / "internal")):
        if not site_dir.is_dir():
            fail(f"Missing Doxygen {site_name} output directory: {site_dir}")
        license_files = [
            p for p in site_dir.iterdir() if p.is_file() and "LICENSE" in p.name
        ]
        if not license_files:
            fail(f"No file containing 'LICENSE' found in {site_name} docs output ({site_dir})")
        if not any(theme_license_text in p.read_text(encoding="utf-8") for p in license_files):
            fail(
                f"{site_name} docs LICENSE file(s) {[p.name for p in license_files]} "
                "do not contain docs/theme/LICENSE text"
            )


def check_zip(zip_path: Path, expected_license: str) -> None:
    if not zip_path.is_file():
        fail(f"Source archive not found: {zip_path}")

    seen_license = False
    seen_cmake = False
    with zipfile.ZipFile(zip_path, "r") as zf:
        for info in zf.infolist():
            name = info.filename
            if info.is_dir():
                continue
            if name in ALLOWED_ZIP_EXACT:
                if name == "LICENSE":
                    seen_license = True
                    content = zf.read(name).decode("utf-8").strip()
                    if content != expected_license:
                        fail("LICENSE inside vmx-src.zip differs from repo LICENSE")
                elif name == "CMakeLists.txt":
                    seen_cmake = True
                continue
            if not any(name.startswith(prefix) for prefix in ALLOWED_ZIP_PREFIXES):
                fail(f"Unexpected file in vmx-src.zip: {name}")

    if not seen_license or not seen_cmake:
        fail("vmx-src.zip is missing LICENSE or CMakeLists.txt")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--repo", type=Path, default=Path("."))
    parser.add_argument("--docs", type=Path, default=None)
    parser.add_argument("--zip", type=Path, default=None)
    args = parser.parse_args()

    theme_license = check_repo_files(args.repo)
    if args.docs is not None:
        check_docs(args.docs, theme_license)
    if args.zip is not None:
        repo_license = (args.repo / "LICENSE").read_text(encoding="utf-8").strip()
        check_zip(args.zip, repo_license)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
