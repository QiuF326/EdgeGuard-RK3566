"""Reserve a distinct Linux board build number, even across build directories."""

import re
import sys
from pathlib import Path


def reserve(root):
    base = (root / "VERSION").read_text().strip()
    if not re.fullmatch(r"[0-9]+\.[0-9]+\.[0-9]+", base):
        raise ValueError("VERSION must be major.minor.patch")
    series, first = base.rsplit(".", 1)
    ledger = root / "artifacts" / "versions"
    ledger.mkdir(parents=True, exist_ok=True)
    number = (
        max(
            [int(first) - 1]
            + [
                int(p.suffix[1:])
                for p in ledger.glob(series + ".*")
                if p.suffix[1:].isdigit()
            ]
        )
        + 1
    )
    while True:
        version = f"{series}.{number}"
        try:
            (ledger / version).mkdir()
            return version
        except FileExistsError:
            number += 1


if __name__ == "__main__":
    dest = Path(sys.argv[1]) / "version.h"
    version = reserve(Path(__file__).resolve().parents[1])
    dest.write_text(f'#pragma once\n#define EDGE_VERSION "{version}"\n')
    print("Board build", version)
