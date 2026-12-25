#!/usr/bin/env python3
"""Write the release's software bill of materials (SPDX 2.3 JSON).

vmx-src.zip holds vmx's own code only, and vmx links nothing but the operating
system's libraries. So the document names one package that is shipped, libpulse,
which vmx opens on Linux if the system has it, and the projects that the tests
and the example fetch when they are built.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import re
import sys
import uuid
from datetime import datetime, timezone
from pathlib import Path
from typing import Any

HOME = "https://github.com/kohsh/vmx"

# Fetched for the tests and the example: (GitHub project, SPDX licence, supplier, use, file with the pin)
DEVELOPMENT = (
    ("google/googletest", "BSD-3-Clause", "Google", "TEST_DEPENDENCY_OF", "tests/CMakeLists.txt"),
    ("ArthurSonzogni/ftxui", "MIT", "Arthur Sonzogni", "DEV_DEPENDENCY_OF", "examples/ftxui-observer/CMakeLists.txt"),
    ("CLIUtils/CLI11", "BSD-3-Clause", "University of Cincinnati", "DEV_DEPENDENCY_OF",
     "examples/ftxui-observer/CMakeLists.txt"),
    ("fmtlib/fmt", "MIT", "Victor Zverovich", "DEV_DEPENDENCY_OF", "examples/ftxui-observer/CMakeLists.txt"),
)


def pin(repo: Path, file: str, project: str) -> tuple[str, str]:
    """(commit, release) that @p file fetches @p project at."""
    text = (repo / file).read_text(encoding="utf-8")
    match = re.search(rf"github\.com/{re.escape(project)}(?:\.git)?\s+GIT_TAG\s+([0-9a-f]{{40}}) # (\S+)", text)
    if not match:
        raise ValueError(f"{file}: {project} isn't pinned as `GIT_TAG <commit> # <release>`")
    return match[1], match[2]


def package(name: str, version: str, licence: str, supplier: str, location: str, purl: str) -> dict[str, Any]:
    return {
        "SPDXID": "SPDXRef-" + re.sub(r"[^A-Za-z0-9.-]+", "-", f"{name}-{version}"),
        "name": name,
        "versionInfo": version,
        "supplier": f"Organization: {supplier}",
        "downloadLocation": location,
        "filesAnalyzed": False,
        "licenseConcluded": licence,
        "licenseDeclared": licence,
        "copyrightText": "NOASSERTION",
        "externalRefs": [{"referenceCategory": "PACKAGE-MANAGER", "referenceType": "purl", "referenceLocator": purl}],
    }


def make(repo: Path, version: str, archive: Path) -> dict[str, Any]:
    root = package("vmx", version, "MIT", "kohsh", f"{HOME}/releases/download/v{version}/{archive.name}",
                   f"pkg:github/kohsh/vmx@v{version}")
    root["packageFileName"] = archive.name
    root["checksums"] = [{"algorithm": "SHA256", "checksumValue": hashlib.sha256(archive.read_bytes()).hexdigest()}]
    packages = [root]
    relations = [("SPDXRef-DOCUMENT", "DESCRIBES", root["SPDXID"])]
    for project, licence, supplier, use, file in DEVELOPMENT:
        commit, release = pin(repo, file, project)
        part = package(project.split("/")[1], release, licence, supplier,
                       f"git+https://github.com/{project}.git@{commit}", f"pkg:github/{project.lower()}@{release}")
        part["comment"] = "Not shipped: only fetched to build vmx's tests or example."
        packages.append(part)
        relations.append((part["SPDXID"], use, root["SPDXID"]))
    pulse = package("libpulse", "14 or newer", "LGPL-2.1-or-later", "PulseAudio", "https://www.freedesktop.org/wiki/Software/PulseAudio/",
                    "pkg:generic/libpulse")
    pulse["comment"] = "Not shipped: on Linux, vmx opens the system's copy at run time."
    packages.append(pulse)
    relations.append((pulse["SPDXID"], "RUNTIME_DEPENDENCY_OF", root["SPDXID"]))
    return {
        "spdxVersion": "SPDX-2.3",
        "dataLicense": "CC0-1.0",
        "SPDXID": "SPDXRef-DOCUMENT",
        "name": f"vmx-{version}",
        "documentNamespace": f"{HOME}/releases/tag/v{version}/sbom-{uuid.uuid4()}",
        "creationInfo": {
            "created": datetime.now(timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ"),
            "creators": ["Organization: kohsh", "Tool: make_sbom.py"],
        },
        "packages": packages,
        "relationships": [
            {"spdxElementId": left, "relationshipType": kind, "relatedSpdxElement": right}
            for left, kind, right in relations
        ],
    }


def main() -> int:
    parser = argparse.ArgumentParser(description=(__doc__ or "").splitlines()[0])
    parser.add_argument("--repo", type=Path, default=Path("."))
    parser.add_argument("--archive", type=Path, required=True)
    parser.add_argument("--out", type=Path, required=True)
    args = parser.parse_args()
    version = re.search(r"^\s*VERSION (\d+\.\d+\.\d+)", (args.repo / "CMakeLists.txt").read_text(encoding="utf-8"), re.M)
    try:
        if not version:
            raise ValueError("CMakeLists.txt: no project version")
        document = make(args.repo, version[1], args.archive)
    except (OSError, ValueError) as error:
        print(f"ERROR: {error}", file=sys.stderr)
        return 1
    args.out.write_text(json.dumps(document, indent=2) + "\n", encoding="utf-8")
    print(f"Wrote {args.out}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
