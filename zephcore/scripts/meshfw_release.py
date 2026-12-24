#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Builds what a release of firmware over LoRa consists of (docs/MESHFW.md), for .github/workflows/meshfw-release.yml.

    meshfw_release.py build GROUP [STEM...]     GROUP: nrf, nrf54l, mg24, esp32
        Every published repeater of the group, with updates over LoRa. Leaves in out/install what goes on a board by cable, and in
        out/builds the builds that patches are made from.
    meshfw_release.py packages OLD NEW OUT
        Patches for every board that is in both folders of builds, unsigned: OUT/*.mfw. A board without a patch is reported, not an error.
"""

from pathlib import Path
import re
import shutil
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[2]
COMMON = "boards/common/"


def run(*args, **kw):
    return subprocess.run([str(a) for a in args], check=True, cwd=ROOT, **kw)


def partition(dts, label):
    """Flash offset of a partition, from the final devicetree"""
    m = re.search(label + r":[^{]*\{[^}]*?\breg = < (0x[0-9a-f]+) ", dts)
    if not m:
        sys.exit(f"no {label} in the devicetree")
    return m[1]


def strip(elf, out):
    """The symbols stay, the patch tool may use them; debug information goes: 200 KB instead of 10 MB."""
    config = (elf.parent / ".config").read_text(), (ROOT / "build/CMakeCache.txt").read_text()
    objcopy = re.search(r"^CMAKE_OBJCOPY:[A-Z]+=(.+)$", config[1], re.M)[1]
    run(objcopy, "--strip-debug", elf, out)


def package(target, stem, install, builds):
    build = ROOT / "build"
    name = f"{stem}-repeater-ota"
    if (build / "zephyr/zephcore-seed.uf2").exists():
        shutil.copy(build / "zephyr/zephcore-seed.uf2", install / f"{name}.uf2")
        if (build / "zephyr/zephcore-seed.zip").exists():
            shutil.copy(build / "zephyr/zephcore-seed.zip", install / f"{name}.zip")
        strip(build / "zephyr/zephyr.elf", builds / f"{stem}.elf")
        return
    app, boot = build / "zephcore/zephyr", build / "mcuboot/zephyr"
    shutil.copy(app / "zephyr.signed.bin", builds / f"{stem}.signed.bin")
    chip = re.search(r"/(esp32[^/]*)|^xiao_(esp32[^/]*)", target)
    if chip:
        dts = (app / "zephyr.dts").read_text()
        size = run(sys.executable, "zephcore/scripts/dts_flash_size.py", app / "zephyr.dts", capture_output=True, text=True).stdout.strip()
        run(
            *(sys.executable, "-m", "esptool", "--chip", chip[1] or chip[2], "merge-bin", "--output", install / f"{name}-merged.bin"),
            *("--flash-mode", "dio", "--flash-freq", "40m", "--flash-size", size),
            *(partition(dts, "boot_partition"), boot / "zephyr.bin", partition(dts, "slot0_partition"), app / "zephyr.signed.bin"),
        )
    else:
        from intelhex import IntelHex

        whole = IntelHex(str(boot / "zephyr.hex"))
        whole.merge(IntelHex(str(app / "zephyr.signed.hex")), overlap="error")
        whole.write_hex_file(str(install / f"{name}.hex"))


def build(group, only):
    install, builds = ROOT / "out/install", ROOT / "out/builds"
    install.mkdir(parents=True, exist_ok=True)
    builds.mkdir(parents=True, exist_ok=True)
    filters = ["repeaters"] if group == "esp32" else []
    rows = run(sys.executable, "zephcore/scripts/board_manifest.py", "matrix", group, *filters, capture_output=True, text=True).stdout
    done, failed = 0, []
    for row in rows.splitlines():
        target, role, variant, confs, stem, *_ = row.split("|")
        if role != "repeater" or variant or (only and stem not in only):
            continue
        nrf52 = group == "nrf"
        confs += f";{COMMON}meshfw.conf" if nrf52 else f";{COMMON}meshfw_mcuboot.conf"
        print(f"::group::{stem}", flush=True)
        try:
            run("west", "build", "-b", target, "zephcore", "--pristine", *([] if nrf52 else ["--sysbuild"]), "--", f"-DEXTRA_CONF_FILE={confs}")
            package(target, stem, install, builds)
            done += 1
        except subprocess.CalledProcessError as e:
            failed.append(stem)
            print(f"::warning::{stem} does not build: {e}")
        print("::endgroup::", flush=True)
    print(f"{done} boards, failed: {' '.join(failed) or 'none'}")
    (ROOT / f"out/failed-{group}.txt").write_text("".join(f"* {x}\n" for x in failed))
    if not done:
        sys.exit("nothing was built")


def packages(old, new, out):
    out.mkdir(parents=True, exist_ok=True)
    made, missing = 0, 0
    for b in sorted(new.iterdir()):
        if not (old / b.name).exists():
            print(f"{b.name}: not in the older release")
            continue
        p = subprocess.run(
            [sys.executable, str(ROOT / "zephcore/tools/meshfw/release.py"), str(old / b.name), str(b), "--out", str(out)],
            capture_output=True,
            text=True,
        )
        if p.returncode:
            missing += 1
            print(f"::warning::{b.name}: no patch: {(p.stderr.strip() or 'failed').splitlines()[-1]}")
        else:
            made += 1
            print(p.stdout.strip())
    print(f"{made} patches, {missing} boards without")


def main():
    if len(sys.argv) >= 3 and sys.argv[1] == "build":
        build(sys.argv[2], sys.argv[3:])
    elif len(sys.argv) == 5 and sys.argv[1] == "packages":
        packages(*map(Path, sys.argv[2:]))
    else:
        sys.exit(__doc__)


if __name__ == "__main__":
    main()
