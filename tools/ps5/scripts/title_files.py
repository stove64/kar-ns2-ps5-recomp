#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""The title's param.json and icon0.png.

    title_files.py --title-id PPSA97292 --name "KAR Recomp" --icon launcher/public/icon.png --out <folder>

param.json as PS5_VulkanTemplate's new-title.py writes it, for a 60 Hz title with 768 MiB of flexible memory (1 GiB is
the most the console grants, the kernel's default is 448 MiB; Kirby used ~613 MB); icon0.png: the launcher's icon at 512x512 on a dark background.
"""
import argparse
import datetime
import json
import re
from pathlib import Path


def param_json(title_id, name):
    label = re.sub(r"[^A-Z0-9]", "", name.upper())[:16].ljust(16, "0")
    param = {
        "ageLevel": {"default": 0},
        "applicationCategoryType": 0,
        "applicationDrmType": "free",
        "attribute": 0,
        "attribute2": 0,
        "attribute3": 0,
        "conceptId": title_id[4:],
        "contentBadgeType": 1,
        "contentId": f"UP9000-{title_id}_00-{label}",
        "contentVersion": "01.000.000",
        "downloadDataSize": 256,
        "gameIntent": {"permittedIntents": [{"intentType": "launchActivity"}]},
        "kernel": {"flexibleMemorySize": 768 << 20},   # 1 GiB left 411 MB of it unused all game long (run 1797298057)
        "localizedParameters": {"defaultLanguage": "en-US", "en-US": {"titleName": name}},
        "masterVersion": "01.00",
        "pubtools": {
            "creationDate": datetime.date.today().strftime("%Y-%m-%d 00:00:00"),
            "loudnessSnd0": "-28.00",
            "toolVersion": "2.00",
        },
        "requiredSystemSoftwareVersion": "0x0000000000000000",
        "sdkVersion": "0x0000000000000000",
        "titleId": title_id,
        "versionFileUri": "",
    }
    return dict(sorted(param.items()))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--title-id", required=True)
    ap.add_argument("--name", required=True)
    ap.add_argument("--icon", required=True)
    ap.add_argument("--out", required=True)
    a = ap.parse_args()
    if not re.fullmatch(r"PPSA\d{5}", a.title_id):
        raise SystemExit("the title id is PPSA and five digits: %s" % a.title_id)
    out = Path(a.out)
    (out / "param.json").write_text(json.dumps(param_json(a.title_id, a.name), indent=2) + "\n")
    from PIL import Image
    icon = Image.open(a.icon).convert("RGBA").resize((448, 448), Image.LANCZOS)
    canvas = Image.new("RGB", (512, 512), (20, 18, 48))
    canvas.paste(icon, (32, 32), icon)
    canvas.save(out / "icon0.png")


if __name__ == "__main__":
    main()
