"""Fail on stray vendor files, media or local machine details in Git's index."""

from pathlib import Path
import re
import subprocess

bad = []
allowed = {
    ".gitignore",
    ".gitattributes",
    ".clang-format",
    "CMakeLists.txt",
    "VERSION",
    "README.md",
    "CHANGELOG.md",
    "NOTICE.md",
}
directories = {".github", "config", "scripts", "src", "docs", "tests"}
suffixes = {".md", ".py", ".cpp", ".h", ".yml", ".json"}
files = subprocess.check_output(["git", "ls-files", "-z"]).decode().split("\0")
for name in filter(None, files):
    p = Path(name)
    if name not in allowed and (
        p.parts[0] not in directories or p.suffix not in suffixes
    ):
        bad.append(name)
        continue
    body = subprocess.check_output(["git", "show", ":" + name])
    if (
        len(body) > 256000
        or b"\x00" in body
        or re.search(
            rb"(?i)(?:192\.168\.\d+\.\d+|/h[o]me/[^/\s]+/|[A-Z]:[\\/]Users[\\/]|BEGIN [A-Z ]*PRIVATE KEY|gh[pousr]_[A-Za-z0-9]{30,})",
            body,
        )
    ):
        bad.append(name)
if bad:
    raise SystemExit("Review before publishing: " + ", ".join(bad))
print("Index check OK:", len(files) - 1, "text files")
