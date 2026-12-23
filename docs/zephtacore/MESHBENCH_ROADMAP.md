# MeshBench roadmap and knowledge record

Record of the Codex session that built MeshBench (2026-12-13 to 2026-12-15, branch `codex/meshbench-phase0`,
merged to `dev`). Read [MESHBENCH.md](MESHBENCH.md) for how to run it and what each case proves.
This file keeps the decisions, the open problems and the plan for what is left.

## Why it exists

MeshBench runs the real RAK4631 UF2 (ZephtaCore repeater and companion) in Renode with a virtual SX1262, next to
official MeshCore firmware, and drives them from pytest. It replaces connecting several boards by USB and wearing
their flash. The firmware under test is not modified to ease simulation.

## Decisions taken

* **GitHub Actions: Ubuntu only.** macOS is for local runs. The repository is public, so runner minutes are free.
* **MeshBench jobs run on manual dispatch only** (no PR trigger, no nightly cron) until the suite is complete and
  its thresholds are known. The `quick` host job keeps its PR trigger.
* **Informational, not a gate.** `continue-on-error` stays. A green workflow does not prove the simulation
  passed: read the JUnit and the evidence artifacts (`meshbench-rak4631`, `meshbench-results`, 7 days).
* **Releases do not depend on MeshBench.** The `host-tests` gate in `build.yml` proposed on the branch was left
  out (see R1).
* Lockstep Renode was tried and rejected (14x slower, outbound expiry before TxDone). Control runs bound their
  window by the official node's `uptime_secs`.

## State by phase

| Phase | Goal | State |
|---|---|---|
| 0 | Viability | Done |
| 1 | pytest + CI | Done |
| 1.1 | Linux runners and cost | Done (Ubuntu only, free) |
| 2 | Protocol and interoperability regressions | Main coverage done |
| 3 | Comparison between releases | Base implemented (`report.py`) |
| 4 | Large virtual networks with `native_sim` | Four nodes validated; `native_sim` pending |
| 5 | Long-duration stability | Short soak passed; long runs pending |
| 6 | Automated hardware bench | Pending |

Last Ubuntu run: 10 of 11 cases passed; every case that uses our firmware passed. Image sizes measured on the
RAK4631 repeater: 346,648 B UF2, 107,748 B RAM. Two CI builds gave byte-identical UF2s.

## Findings worth keeping

* Real interoperability ZephtaCore companion <-> official MeshCore 1.19.0: contact discovery, encrypted private
  messages and ACK.
* A real half-duplex start-up collision was reproduced (evidence kept in the run artifacts).
* The official-only control with three MeshCore nodes retransmits intermittently. The failure and its evidence were
  kept; the cause is unknown.
* `ZTC-BBS-037` (BBS checkers test) fails on `dev` as well, independent of MeshBench: 604 of 605 host tests pass.
* `tests/run.py run --sanitize` aborts on macOS Apple Silicon (`zephcore_unit --list`, SIGABRT); it runs on Ubuntu.
* ESP32-S3 (Heltec V3) in QEMU is blocked: `firmware.import` rejects the sysbuild merged image (no partition table
  at 0x8000). See MESHBENCH.md.
* Zephyr nodes send an autonomous NodeInfo about 30 s after boot and retry the first-boot RNG; scenarios wait for both.

## Pending work, in order

| Id | Task | Done when |
|---|---|---|
| R1 | Fix `ZTC-BBS-037`; then decide whether `build.yml` gets a `host-tests` gate | Host suite 605/605 on `dev` |
| R2 | Find the cause of the intermittent official-only control (3 MeshCore nodes) | Cause named with evidence, or the case documented as an emulator artefact |
| R3 | Repeat the manual dispatch at least 10 times and record pass rate and duration per case | Table of results; thresholds chosen from it |
| R4 | Turn MeshBench on for PRs (path-filtered to firmware, `tests/meshbench`, workflow) and nightly, still informational | R3 stable; change in a separate PR |
| R5 | Promote stable cases to a required check | Cases with no flake in R3 |
| R6 | Phase 3: automatic report against last stable ZephtaCore, ZephCore upstream and official MeshCore (delivery, ACK, P95 latency, retransmissions, RAM, flash); run it after every upstream sync | `report.py` output attached to each sync record |
| R7 | Phase 2 gaps: duplicates, contact and queue saturation, direct vs flood routing at scale | New cases in `test_relay.py` |
| R8 | Phase 4: `native_sim` + `virtual-sx1262` (spec in NATIVE_SIM_VIRTUAL_RADIO.md): small networks, then load. The Linux port still needs physical SPI/GPIO, so the virtual chip boundary must be built first | 20+ nodes in one run |
| R9 | Phase 5: long runs (hours), memory and flash drift, queue growth | Soak report with trends |
| R10 | Other boards and roles: ESP32-S3 (unblock partition table or call QEMU directly), ProMicro, T1000-E | One non-RAK4631 case passing |
| R11 | BLE and persistence beyond `reboot` in one Renode instance (flash is not kept across Renode launches) | Documented limit or fix |
| R12 | Phase 6: automated hardware bench (`test_hil.py`, HIL_BENCH.md), never executed on hardware yet | First run on a real board, with the PR stating which one |

## Tooling for agents (not built yet)

No MCP server exists for this kind of simulation (searched 2026-12-15). Plan:

1. A small MCP server over `tests/meshbench/` with `list_scenarios`, `run_scenario(name, soak?)` and
   `get_report`, returning only the JUnit summary and the relevant trace lines. The `sim-server.ts` of
   [dpup/meshcore-mcp](https://github.com/dpup/meshcore-mcp) is a reference for the MCP side.
2. A custom agent in `.claude/agents/` on Haiku that uses it, so routine regression runs spend few tokens.
3. Keep the dispatch of the GitHub workflow (`gh workflow run tests.yml`) as the CI entry point for the agent.

## How to run it now

* Local (macOS arm64 seeded workspace): see MESHBENCH.md, "Phase 1 — run the checks".
* CI: `gh workflow run tests.yml --ref <branch>` (add `-f soak=true` for the ten-advert soak), then download
  `meshbench-results`, `meshbench-bbs-results` and `meshbench-esp32s3-results`.
