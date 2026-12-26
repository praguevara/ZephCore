#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Plants one bug at a time in a copy of the core and shows which test notices. Exit 1 if one gets through.

    mutants.py [words of the name]

White space does not count when the text to replace is looked up, so the formatter may move it."""
import re
import shutil
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
LIB = HERE / "../../zephcore/lib/meshfw"
BUILD = HERE / "build"
COPY = BUILD / "mutant"
IMAGES = "build/images"

# A second check makes these redundant: reported, but no failure. A trial refuses fw get and starts without an order; zota_put()
# checks place and length; an order names one package, and that one was checked when it came.
REDUNDANT = {"rebuild allowed during a trial", "offers taken during a trial", "half-written frame length trusted",
             "package not checked again when arming"}

MUTANTS = [  # name, text in the core, what replaces it
    ("old bits survive a new manifest",
     "\tm->pieces_here = 0;\n\tmemset(m->have, 0, sizeof(m->have));\n\tmemset(m->rounds",
     "\tmemset(m->rounds"),
    ("piece stored without checking its tag",
     "\treturn !memcmp(want, got, ZOTA_TAG);\n",
     "\treturn 1;\n"),
    ("rebuilt image not hashed",
     "return memcmp(h, m->manifest.to, 32) ? JOB_E_HASH :",
     "return 0 ? JOB_E_HASH :"),
    ("store cleaned during a trial",
     "\tif (bad && !m->trial) {",
     "\tif (bad) {"),
    ("rebuild allowed during a trial",
     "} else if (!m->trial && !m->phase && !m->cfg.install && !paused(m) && m->package == PKG_FULL",
     "} else if (!paused(m) && m->package == PKG_FULL"),
    ("offers taken during a trial",
     "\tif (!m->cfg.goal || m->trial || m->phase || !m->image_sha_ok || !m->enrolled ||",
     "\tif (!m->cfg.goal || m->phase || !m->image_sha_ok || !m->enrolled ||"),
    ("failed release not remembered",
     "\t\tm->cfg.failed = m->version > m->cfg.failed ? m->version : m->cfg.failed;\n",
     ""),
    ("any version installs",
     "!mfw_goal_here(m) || m->cfg.goal != v",
     "!mfw_goal_here(m)"),
    ("fingerprint of an offer not compared",
     "\tif (memcmp(id, m->cfg.goal_id, ZOTA_ID) != 0) {",
     "\tif (0) {"),
    ("a loaded package passes for the one ordered",
     "\t       !memcmp(m->id, m->cfg.goal_id, ZOTA_ID);",
     "\t       true;"),
    ("fw back ignores the settings number",
     "} else if (m->cfg.back_settings < m->settings && !force) {",
     "} else if (0) {"),
    ("counter does not change",
     "\tf[1] = ++m->frame_ctr;",
     "\tf[1] = m->frame_ctr;"),
    ("package not checked again when arming",
     "if (mfw_package_admit(m, &m->manifest) || !mfw_goal_here(m)) {",
     "if (0) {"),
    ("identity not saved before arming",
     "m->port.save_critical(m->port.ctx, m->manifest.settings)) {\n\t\tbad",
     "0) {\n\t\tbad"),
    ("confirms without the relay proof",
     "\tif (up >= TRIAL_MIN && !(MESHFW_EV_ALL &",
     "\tif (up >= TRIAL_MIN && !(MESHFW_EV_TRACE &"),
    ("relay proof waived after five minutes",
     "\tif (miss && uptime(m) < TRIAL_MIN && !m->install_force) {",
     "\tif (0) {"),
    ("evidence of the first hours is enough",
     "\t\tm->second_half = 1;\n\t\tm->proofs = 0;\n",
     "\t\tm->second_half = 1;\n"),
    ("lost identity ignored",
     "if (!m->port.identity_ok(m->port.ctx)) {\n\t\t\tmfw_trial_leave",
     "if (0) {\n\t\t\tmfw_trial_leave"),
    ("confirms without the identity",
     "if (!m->port.identity_ok(m->port.ctx)) {\n\t\tm->note",
     "if (0) {\n\t\tm->note"),
    ("fw back forgets to confirm the old image",
     "\tif (m->cfg.install == INSTALL_BACK && m->version == m->cfg.to) {\t/*",
     "\tif (0) {\t/*"),
    ("way back not given up before the rebuild",
     "\t\t\t\tm->cfg.back_to = 0;\n\t\t\t\tif (mfw_cfg_save(m)) {",
     "\t\t\t\tif (mfw_cfg_save(m)) {"),
    ("budget counts one hop only",
     "* (to->count + 1u);\n}",
     "* 1u;\n}"),
    ("sends into other packets",
     "if (!m->port.idle(m->port.ctx)) {",
     "if (0) {"),
    ("the budget is not kept",
     "if (used + air > limit &&",
     "if (0 &&"),
    ("way back in the request not reversed",
     "mfw_path_put(f + HDR_WANT - 1, &m->cfg.route, true)",
     "mfw_path_put(f + HDR_WANT - 1, &m->cfg.route, false)"),
    ("page record written first",
     "\treturn !area_read(m, MESHFW_STATE, page * PAGE + slot * SLOT, r, SLOT) &&\n\t       rd32(r + 4 + BODY) == mfw_crc32(r, 4 + BODY) && r[1] == 1;",
     "\treturn !area_read(m, MESHFW_STATE, page * PAGE + slot * SLOT, r, SLOT) && r[1] == 1;"),
    ("pieces sent again and again",
     "\t\tclrb(d->wanted, at);\n",
     ""),
    ("neighbour's trial ignored",
     "if (mfw_neighbour_busy(m)) {\n\t\treturn \"a neighbour",
     "if (0) {\n\t\treturn \"a neighbour"),
    ("half-written frame length trusted",
     "if (m->package != PKG_PART || memcmp(f + 2, m->id, 4) || i >= m->pieces || len - HDR_PIECE != mfw_place_len(m, i)) {",
     "if (m->package != PKG_PART || memcmp(f + 2, m->id, 4)) {"),
    ("due but blocked frames make tick spin",
     "\t\t\tif (!m->want_at) {\t/*",
     "\t\t\tif (wake_at(m, m->want_at ? m->want_at : m->deadline), 0) {\t/*"),
    ("an update installs without being told",
     "if (!m->cfg.auto_install || m->trial",
     "if (m->trial"),
]


def pattern(text):
    return re.compile(r"\s*".join(re.escape(t) for t in re.findall(r"\w+|[^\w\s]", text)))


def plant(name, old, new):
    shutil.rmtree(COPY, ignore_errors=True)
    shutil.copytree(LIB, COPY)
    hits = [(f, m) for f in sorted(COPY.glob("meshfw*.c")) for m in pattern(old).finditer(f.read_text())]
    if len(hits) != 1:
        sys.exit(f"mutant {name!r}: text found {len(hits)} times")
    f, m = hits[0]
    text = f.read_text()
    f.write_text(text[:m.start()] + new + text[m.end():])


def build(main, out):
    sources = [main, "world.c", *COPY.glob("*.c")]
    return subprocess.run(["gcc", "-std=gnu11", "-w", "-O2", "-I.", f"-I{COPY}", "-DZC_CRC_EXTERN",
                           "-o", out, *sources, "-lm"], cwd=HERE, capture_output=True, text=True)


def run(*cmd):
    try:
        r = subprocess.run(cmd, cwd=HERE, capture_output=True, text=True, timeout=300)
        return r.returncode, r.stdout
    except subprocess.TimeoutExpired:
        return 99, "FAIL timeout:"


def noticed():
    """The first test that fails, or None"""
    rc, out = run("build/m_rules", IMAGES, "", "stop")
    fails = [line.split(":")[0].removeprefix("FAIL ") for line in out.splitlines() if line.startswith("FAIL")]
    if fails or rc:
        return "rule test " + (fails or ["crash"])[0]
    rc, out = run("build/m_sim", IMAGES, "all", "2")
    fails = [line.split(",")[0].replace("  VIOLATION ", "") for line in out.splitlines() if "VIOLATION" in line]
    if fails or rc:
        return "simulation " + (fails or ["crash"])[0]
    return None


def main():
    wanted = " ".join(sys.argv[1:])
    missed = 0
    for name, old, new in MUTANTS:
        if wanted not in name:
            continue
        plant(name, old, new)
        for source, out in (("rules.c", "build/m_rules"), ("sim.c", "build/m_sim")):
            r = build(source, out)
            if r.returncode:
                sys.exit(f"mutant {name!r} does not build:\n{r.stderr[:600]}")
        by = noticed()
        redundant = not by and name in REDUNDANT
        missed += not by and not redundant
        print(f"{'caught' if by else 'harmless' if redundant else 'MISSED':9} {name:50} {by or ''}", flush=True)
    sys.exit(1 if missed else 0)


if __name__ == "__main__":
    main()
