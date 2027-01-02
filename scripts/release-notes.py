#!/usr/bin/env python3
"""Extract one exact, nonempty version section from a Keep a Changelog file."""

import argparse
from pathlib import Path
import re
import sys


RELEASE_HEADING = re.compile(r"^## \[([^\]]+)\](?:[ \t].*)?$")


def extract_notes(changelog, tag):
    if not tag or tag.casefold() == "unreleased":
        raise ValueError("release tags must name a version, not Unreleased")

    lines = changelog.splitlines()
    matches = [index for index, line in enumerate(lines)
               if (match := RELEASE_HEADING.fullmatch(line)) and match[1] == tag]
    if not matches:
        raise ValueError(f"no changelog section for tag {tag!r}; add its version heading before tagging")
    if len(matches) != 1:
        raise ValueError(f"duplicate changelog sections for tag {tag!r}; keep only one")

    start = matches[0] + 1
    end = next((index for index in range(start, len(lines))
                if lines[index].startswith("## ")), len(lines))
    while start < end and not lines[start].strip():
        start += 1
    while end > start and not lines[end - 1].strip():
        end -= 1
    body = lines[start:end]
    if not any(line.strip() and not line.lstrip().startswith("#") for line in body):
        raise ValueError(f"changelog section for tag {tag!r} is empty; add release notes before tagging")
    return "\n".join(body) + "\n"


def verify_metadata(root, tag):
    if not re.fullmatch(r"[0-9]+\.[0-9]+\.[0-9]+", tag):
        raise ValueError(f"release tag {tag!r} must be a plain semantic version")
    entries = {
        "EfiMiragePkg.dec": (r"PACKAGE_VERSION\s*=\s*([0-9.]+)", tag),
        "EfiMiragePkg.dsc": (r"PLATFORM_VERSION\s*=\s*([0-9.]+)", tag),
    }
    for name in ("EfiMirageDxe/EfiMirageDxe.inf", "Application/Loader/Loader.inf",
                 "Application/SecureBootTest/SecureBootTest.inf",
                 "Application/SecureBootRuntimeTest/SecureBootRuntimeTest.inf"):
        entries[name] = (r"VERSION_STRING\s*=\s*([0-9.]+)", tag)
    numeric = ",".join((*tag.split("."), "0"))
    resource = (root / "Application/EfiDSEFix/src/resource.rc").read_text()
    for field in ("FILEVERSION", "PRODUCTVERSION"):
        match = re.search(rf"(?m)^\s*{field}\s+([0-9,]+)\s*$", resource)
        if not match or match[1] != numeric:
            raise ValueError(f"release tag {tag!r} does not match resource.rc {field}")
    for field in ("FileVersion", "ProductVersion"):
        match = re.search(rf'(?m)^\s*VALUE "{field}", "([0-9.]+)"\s*$', resource)
        if not match or match[1] != tag:
            raise ValueError(f"release tag {tag!r} does not match resource.rc {field}")
    for filename, (pattern, expected) in entries.items():
        match = re.search(rf"(?m)^\s*{pattern}\s*$", (root / filename).read_text())
        if not match or match[1] != expected:
            raise ValueError(f"release tag {tag!r} does not match {filename}")


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("tag", help="tag matching a changelog version heading exactly")
    parser.add_argument("--changelog", type=Path, default=Path("CHANGELOG.md"))
    parser.add_argument("--verify-metadata", action="store_true",
                        help="require this tag to match the package, modules, and Windows resource")
    args = parser.parse_args(argv)
    try:
        notes = extract_notes(args.changelog.read_text(encoding="utf-8-sig"), args.tag)
        if args.verify_metadata:
            verify_metadata(args.changelog.resolve().parent, args.tag)
    except (OSError, UnicodeError, ValueError) as error:
        print(f"error: {error}", file=sys.stderr)
        return 1
    sys.stdout.write(notes)
    return 0


if __name__ == "__main__":
    sys.exit(main())
