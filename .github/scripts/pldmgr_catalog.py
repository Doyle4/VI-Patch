#!/usr/bin/env python3
"""Build the Payload Manager source files for one VI-Patch release.

Writes payloads.json (the catalog) and icons.json (its icon) into --out.
Both are uploaded to the release, so the source URL users add stays fixed:

    https://github.com/<repo>/releases/latest/download/payloads.json

Format: https://github.com/itsPLK/ps5-payload-manager/blob/main/CUSTOM_REPOSITORIES.md
"""

import argparse
import base64
import hashlib
import json
import os
import re
import sys

ELF_NAME = "vi-patch.elf"
ICON_KEY = "vi-patch"
MAX_ICON_URI = 12288  # Payload Manager limit for one icon data URI


def sha256(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 16), b""):
            h.update(chunk)
    return h.hexdigest()


def main():
    p = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    p.add_argument("--repo", required=True, help="owner/name, e.g. ZiZc3/VI-Patch")
    p.add_argument("--tag", required=True, help="release tag, e.g. v1.9.2")
    p.add_argument("--date", required=True, help="release date, YYYY-MM-DD")
    p.add_argument("--elf", required=True, help="path to the released vi-patch.elf")
    p.add_argument("--icon", required=True, help="128x128 PNG")
    p.add_argument("--out", required=True, help="output directory")
    a = p.parse_args()

    if not re.fullmatch(r"\d{4}-\d{2}-\d{2}", a.date):
        sys.exit(f"bad --date {a.date!r}, want YYYY-MM-DD")
    if not os.path.getsize(a.elf):
        sys.exit(f"{a.elf} is empty")
    with open(a.elf, "rb") as f:
        if f.read(4) != b"\x7fELF":
            sys.exit(f"{a.elf} is not an ELF file")

    with open(a.icon, "rb") as f:
        icon = "data:image/png;base64," + base64.b64encode(f.read()).decode()
    if len(icon) > MAX_ICON_URI:
        sys.exit(f"icon data URI is {len(icon)} chars, limit is {MAX_ICON_URI}")

    gh = f"https://github.com/{a.repo}"
    catalog = {
        "name": "VI-Patch",
        "icons_url": "icons.json",
        "payloads": [
            {
                "id": "vi-patch",
                "name": "VI-Patch",
                "filename": ELF_NAME,
                "url": f"{gh}/releases/download/{a.tag}/{ELF_NAME}",
                "version": a.tag,
                "last_update": a.date,
                "checksum": sha256(a.elf),
                "category": "Games",
                "author": a.repo.split("/")[0],
                "description": "Patches for Grand Theft Auto VI. "
                "Load it before you start the game.",
                "details_url": f"https://raw.githubusercontent.com/{a.repo}/{a.tag}/README.md",
                "source": gh,
                "icon_key": ICON_KEY,
            }
        ],
    }

    os.makedirs(a.out, exist_ok=True)
    for name, data in (("payloads.json", catalog), ("icons.json", {"icons": {ICON_KEY: icon}})):
        with open(os.path.join(a.out, name), "w") as f:
            json.dump(data, f, indent=2)
            f.write("\n")
    print(json.dumps(catalog["payloads"][0], indent=2))


if __name__ == "__main__":
    main()
