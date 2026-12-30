#!/usr/bin/env python3
"""Check local Markdown links and heading anchors in tracked documentation."""
from pathlib import Path
import re
import subprocess
import sys
from urllib.parse import unquote, urlsplit

ROOT = Path(__file__).resolve().parent.parent
LINK = re.compile(r"\[[^\]\n]+\]\(([^\s)]+)\)")
HEADING = re.compile(r"^#{1,6}\s+(.+?)\s*#*\s*$")


def prose(path):
    """Ignore fenced examples, which can contain Markdown-shaped text."""
    fence = None
    for number, line in enumerate(path.read_text(encoding="utf-8").splitlines(), 1):
        marker = re.match(r"^\s*(```+|~~~+)", line)
        if marker:
            token = marker.group(1)
            if fence is None:
                fence = token
            elif token[0] == fence[0] and len(token) >= len(fence):
                fence = None
        elif fence is None:
            yield number, line


def anchors(path):
    result = set()
    for _, line in prose(path):
        heading = HEADING.match(line)
        if heading:
            slug = re.sub(r"[^\w\- ]", "", heading.group(1).lower()).replace(" ", "-")
            candidate = slug
            duplicate = 1
            while candidate in result:
                candidate = f"{slug}-{duplicate}"
                duplicate += 1
            result.add(candidate)
    return result


def main():
    tracked = subprocess.check_output(
        ["git", "ls-files", "-z"], cwd=ROOT
    ).decode().split("\0")
    errors = []
    for name in filter(lambda name: name.endswith(".md"), tracked):
        source = ROOT / name
        if not source.is_file():
            continue  # A staged deletion is not a documentation input.
        for number, line in prose(source):
            for link in LINK.findall(line):
                uri = urlsplit(link)
                if uri.scheme or uri.netloc:
                    continue  # External destinations are not network-checked.
                target = (source.parent / unquote(uri.path)).resolve() if uri.path else source
                if not target.is_relative_to(ROOT) or not target.exists():
                    errors.append(f"{name}:{number}: missing local link {link}")
                elif uri.fragment and target.suffix.lower() == ".md":
                    if unquote(uri.fragment) not in anchors(target):
                        errors.append(f"{name}:{number}: missing heading {link}")
    if errors:
        print("\n".join(errors), file=sys.stderr)
        return 1
    print("Tracked Markdown local links and heading anchors passed.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
