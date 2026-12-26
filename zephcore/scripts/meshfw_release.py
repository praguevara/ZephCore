#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Builds what a release of firmware over LoRa consists of (docs/MESHFW.md), for .github/workflows/meshfw-release.yml.

    meshfw_release.py build GROUP [STEM...]     GROUP: nrf, nrf54l, mg24, esp32
        The repeaters of the group that are in RELEASED, or the ones named, with updates over LoRa. Leaves in out/install what goes
        on a board by cable, and in out/builds the builds that patches are made from.
    meshfw_release.py packages OLD NEW OUT [SOURCE]
        Patches for every board that is in both folders of builds, OUT/*.mfw. A board without a patch is reported, not an error.
        SOURCE: a checkout of the older release. Each patch is then unpacked with that code too, which is what the nodes run.
"""

import os
from pathlib import Path
import re
import shutil
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[2]
COMMON = "boards/common/"
BLANK = 0x10000  # MCUboot's record of a swap is shorter on every board
# Boards of the releases and their option. Others build too (docs/MESHFW.md), and join when somebody has tried one. A board never changes
# its option afterwards: nodes keep the flash layout of their first install.
RELEASED = {"sensecap_solar": "meshfw_ext", "heltec_wifi_lora32_v43-esp32s3-procpu": "meshfw_mcuboot"}


def run(*args, **kw):
    return subprocess.run([str(a) for a in args], check=True, cwd=ROOT, **kw)


def partition(dts, label):
    """Flash offset and size of a partition, from the final devicetree"""
    m = re.search(label + r":[^{]*\{[^}]*?\breg = < (0x[0-9a-f]+) (0x[0-9a-f]+) >", dts)
    if not m:
        sys.exit(f"no {label} in the devicetree")
    return int(m[1], 16), int(m[2], 16)


def layout(dts, out):
    """Where everything lies in the flash. A node keeps the loader and the layout of its first install."""
    found = re.findall(r"(\w+): partition@[^{]*\{[^}]*?\breg = < (0x[0-9a-f]+) (0x[0-9a-f]+) >", re.sub(r"/\*.*?\*/", "", dts, flags=re.S))
    out.write_text("".join(f"{name} {start} {size}\n" for name, start, size in sorted(found)))


def moved(old, new):
    """Partitions that the older release has and the newer one has elsewhere"""
    if not old.exists():
        return []
    a, b = (dict(x.split(" ", 1) for x in f.read_text().splitlines()) for f in (old, new))
    return [name for name in a if b.get(name) != a[name]]


def strip(elf, out):
    """The symbols stay, the patch tool may use them; debug information goes: 200 KB instead of 10 MB."""
    config = (elf.parent / ".config").read_text(), (ROOT / "build/CMakeCache.txt").read_text()
    objcopy = re.search(r"^CMAKE_OBJCOPY:[A-Z]+=(.+)$", config[1], re.M)[1]
    run(objcopy, "--strip-debug", elf, out)


def package(target, stem, variant, install, builds):
    build = ROOT / "build"
    name = "-".join(filter(None, (stem, variant, "repeater-ota")))
    if (build / "zephyr/zephcore-seed.uf2").exists():
        shutil.copy(build / "zephyr/zephcore-seed.uf2", install / f"{name}.uf2")
        if (build / "zephyr/zephcore-seed.zip").exists():
            shutil.copy(build / "zephyr/zephcore-seed.zip", install / f"{name}.zip")
        strip(build / "zephyr/zephyr.elf", builds / f"{stem}.elf")
        layout((build / "zephyr/zephyr.dts").read_text(), builds / f"{stem}.layout")
        return
    app, boot = build / "zephcore/zephyr", build / "mcuboot/zephyr"
    shutil.copy(app / "zephyr.signed.bin", builds / f"{stem}.signed.bin")
    chip = re.search(r"/(esp32[^/]*)|^xiao_(esp32[^/]*)", target)
    dts = (app / "zephyr.dts").read_text()
    layout(dts, builds / f"{stem}.layout")
    # The end of slot 0 has to be blank too: a swap that was going on there would else be finished over the new image.
    start, size0 = partition(dts, "slot0_partition")
    end = start + size0
    if chip:
        blank = build / "blank.bin"
        blank.write_bytes(b"\xff" * BLANK)
        size = run(sys.executable, "zephcore/scripts/dts_flash_size.py", app / "zephyr.dts", capture_output=True, text=True).stdout.strip()
        run(
            *(sys.executable, "-m", "esptool", "--chip", chip[1] or chip[2], "merge-bin", "--output", install / f"{name}-merged.bin"),
            *("--flash-mode", "dio", "--flash-freq", "40m", "--flash-size", size),
            *(hex(partition(dts, "boot_partition")[0]), boot / "zephyr.bin", hex(start), app / "zephyr.signed.bin"),
            *(hex(end - BLANK), blank),
        )
    else:
        from intelhex import IntelHex

        whole = IntelHex(str(boot / "zephyr.hex"))
        image = IntelHex(str(app / "zephyr.signed.hex"))
        flash = image.minaddr() - start  # partitions count from there: 0 on nRF54L, 0x08000000 on MG24
        whole.merge(image, overlap="error")
        slot1, size1 = partition(dts, "slot1_partition")
        for a, b in ((end - BLANK, end), (slot1 + size1 - 8192, slot1 + size1)):  # no gaps to fill here: slot 1 too
            whole.puts(flash + a, b"\xff" * (b - a))
        if (whole.minaddr(), whole.maxaddr() + 1) != (flash, flash + slot1 + size1):
            sys.exit(f"{name}.hex reaches from {whole.minaddr():#x} to {whole.maxaddr():#x}, outside the flash")
        whole.write_hex_file(str(install / f"{name}.hex"))


def build(group, only):
    install, builds = ROOT / "out/install", ROOT / "out/builds"
    install.mkdir(parents=True, exist_ok=True)
    builds.mkdir(parents=True, exist_ok=True)
    filters = ["repeaters"] if group == "esp32" else []
    rows = run(sys.executable, "zephcore/scripts/board_manifest.py", "matrix", group, *filters, capture_output=True, text=True).stdout
    done, failed = 0, []
    revision = os.environ.get("MESHFW_REVISION") or "0"
    extra = [f"-DCONFIG_ZEPHCORE_MESHFW_REVISION={revision}"] if revision != "0" else []
    for row in rows.splitlines():
        target, role, variant, confs, stem, *_ = row.split("|")
        if role != "repeater" or variant not in ("", "zephtacore") or stem not in (only or RELEASED):
            continue
        nrf52 = group == "nrf"
        confs += f";{COMMON}{RELEASED.get(stem, 'meshfw' if nrf52 else 'meshfw_mcuboot')}.conf"
        print(f"::group::{stem}", flush=True)
        try:
            run("west", "build", "-b", target, "zephcore", "--pristine", *([] if nrf52 else ["--sysbuild"]), "--", f"-DEXTRA_CONF_FILE={confs}", *extra)
            package(target, stem, variant, install, builds)
            done += 1
        except (subprocess.CalledProcessError, SystemExit, OSError) as e:
            failed.append(stem)
            print(f"::warning::{stem} does not build: {e}")
        print("::endgroup::", flush=True)
    print(f"{done} boards, failed: {' '.join(failed) or 'none'}")
    (ROOT / f"out/failed-{group}.txt").write_text("".join(f"* {x}\n" for x in failed))
    if not done:
        sys.exit("nothing was built")


def packages(old, new, out, source=None):
    out.mkdir(parents=True, exist_ok=True)
    made, missing = 0, 0
    for b in sorted(x for x in new.iterdir() if x.suffix != ".layout"):
        if not (old / b.name).exists():
            print(f"{b.name}: not in the older release")
            continue
        layouts = [d / f"{b.name.split('.')[0]}.layout" for d in (old, new)]
        if gone := moved(*layouts):
            missing += 1
            print(f"::warning::{b.name}: no patch: {', '.join(gone)} moved in the flash, so this step needs the cable")
            continue
        node = ["--node-source", str(source)] if source else []
        p = subprocess.run(
            [sys.executable, str(ROOT / "zephcore/tools/meshfw/release.py"), str(old / b.name), str(b), "--out", str(out), *node],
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
    elif len(sys.argv) in (5, 6) and sys.argv[1] == "packages":
        packages(*map(Path, sys.argv[2:]))
    else:
        sys.exit(__doc__)


if __name__ == "__main__":
    main()
