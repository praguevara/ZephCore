"""Validate a generated application and print its measured artifact hashes."""
import argparse
import hashlib
import json
from pathlib import Path
import subprocess
import sys


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("platform", choices=("esp32", "nrf"))
    parser.add_argument("board", help="expected CONFIG_BOARD, without qualifiers")
    parser.add_argument("build", type=Path)
    parser.add_argument("--experimental", action="store_true")
    args = parser.parse_args()
    root = Path(__file__).resolve().parents[4]
    build = args.build.resolve()
    app = build / ("zephcore/zephyr" if args.platform == "esp32" else "zephyr")
    settings = {}
    for line in (app / ".config").read_text().splitlines():
        key, sep, value = line.partition("=")
        if sep and key.startswith("CONFIG_"):
            settings[key] = value.strip('"')
    if settings.get("CONFIG_BOARD") != args.board:
        parser.error(f"expected {args.board}, got {settings.get('CONFIG_BOARD')}")
    cmd = [sys.executable, str(root / "zephcore/scripts/bbs_layout.py"),
           args.platform, "--build", str(build)]
    if args.experimental:
        cmd.append("--experimental")
    check = subprocess.run(cmd, cwd=root, stdout=subprocess.PIPE, text=True)
    if check.returncode:
        return check.returncode
    names = (["zephyr.signed.bin"] if args.platform == "esp32"
             else ["zephyr.hex", "zephyr.uf2", "zephyr.zip"])
    artifacts = {}
    for name in names + [".config", "zephyr.dts"]:
        data = (app / name).read_bytes()
        artifacts[name] = {"bytes": len(data), "sha256": hashlib.sha256(data).hexdigest()}
    features = ["ZEPHCORE_REPEATER_BBS", "ZEPHCORE_BBS_LITE", "ZEPHCORE_BBS_QSPI",
                "ZEPHCORE_BBS_MAX_POSTS_PER_BOARD", "ZEPHCORE_SD_FWID"]
    print(json.dumps({"board": args.board, "experimental_check": args.experimental,
                      "layout": check.stdout.strip(), "artifacts": artifacts,
                      "config": {k: settings.get("CONFIG_" + k) for k in features}},
                     indent=2))
    return 0


if __name__ == "__main__":
    sys.exit(main())
