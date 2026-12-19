# Seguimiento de pendientes ZephtaCore

La base de la beta es 1.19.1-ztc.1. Consultar el [informe de la rama](BBS_BETA_RESULTS.md) y el [plan actualizado](BBS_SAFE_STORAGE_PLAN.md) antes de repetir los ensayos históricos de 1.19.0. Las pruebas físicas pendientes pasan a la comunidad en equipos recuperables.

Referencias principales:
- [BBS_STORAGE_VALIDATION.md](BBS_STORAGE_VALIDATION.md) — estado actual de pruebas, compilaciones y hardware.
- [BBS_SAFE_STORAGE_PLAN.md](BBS_SAFE_STORAGE_PLAN.md) — plan completo de almacenamiento seguro y criterios de aceptación (§8).
- [BBS_RELEASE_CHECK.md](BBS_RELEASE_CHECK.md) — comprobaciones de cliente/BLE/multiequipo previas a publicación y resumen de T20–T26.
- [MESHBENCH_ROADMAP.md](MESHBENCH_ROADMAP.md) — hoja de ruta de simulación `R1–R12`.
- [SIMULATION_ALTERNATIVES.md](SIMULATION_ALTERNATIVES.md) — MeshBench, QEMU, Wokwi, Renode, `native_sim` y banco HIL.
- [ztc ADR 0042](../adr/ztc/0042-bbs-safe-storage.md) — invariantes de particiones, reservas y recuperación.

---

## 1. Para cerrar la release de BBS (`1.19.0-ztc.2`)

### 1.1. Hardware pendiente (P0 / P1)
- [x] **Heltec V4.3** *(ya promocionada en `zephcore.yml` con `bbs_internal_16: true`, apagada por defecto hasta `mc.bbs.enable on`; ciclo `off/reboot/on`, `post/del`, HTTP Wi-Fi OTA, corrupción/recuperación y sync LoRa + R06 ya verificados en placa)*:
  - [x] Máximos de pila y actividad en reposo (`get mem` / `get loop.wakes`, BBS ON vs OFF): medidos en placa tras `post`/`del`/`repair` (`main` pico `5780/8192 B`, `bbs` pico `2740/4096 B`, `0,72 wakes/s` ON vs `0,73/s` OFF); consumo eléctrico real en mA descartado por el usuario (requiere amperímetro USB / PPK2 externo).
  - [x] Rotación y preservación de mensajes fijados sin desgastar la flash física de la placa: cubierto por tests de host (`ZTC-BBS-074` al 90 %, `ZTC-BBS-078` pines, `ZTC-BBS-003` persistencia; **631/631** superados) y emulación Renode `160 KiB` (`bbs_lite`, rotación `140 -> 134` + `reboot` + `repair err=0`).
- [x] **ThinkNode M1 (QSPI `/ext/bbs`)** *(validado en placa para esta release: Companion -> Repetidor, `enable on`, 2 posts, `reboot` persistente, `repair` -> `err=0`, `reset confirm` conservando los `80 KiB` previos de `/ext` sin formatear, y sync LoRa + R06)*:
  - Pruebas adicionales (archivo testigo explícito en `/ext` fuera de `/ext/bbs`, fallo de montaje y cortes de alimentación durante `repair`/`reset`/compactación) pospuestas para después de la release por decisión del usuario (ver §3.1).
- [ ] **ProMicro SX1262 / LR2021 (`bbs_lite`, sigue experimental fuera de release)**:
  - [x] Emulación `bbs_lite` (`160 KiB`) en Renode (`rak4631` + `bbs_lite.conf`/`overlay`): arranque `lite /bbs`, `mount-failed` en flash virgen, `reset confirm` → `online`, exclusión de `sync`, rotación limpia `140 -> 134` posts (`budget=8192 B`), persistencia tras `reboot` y `mc.bbs.repair` (`err=0 checked=134 fixed=0`).
  - [x] Artefactos `promicro_sx1262` (`bbs_lite` `0x84608 < 0xa8000` y estándar `0x7ab3c < 0xd0000`) compilados y validados con `bbs_layout.py`, y empaquetado `promicro_sx1262-repeater-zephtacore-bbs-lite-experimental-*.{uf2,zip}` como descarga separada en `1.19.0-ztc.2` para pruebas comunitarias de bootloader (manteniendo intacta la imagen estándar).
  - [ ] Auditar bootloaders reales desplegados (Adafruit DFU single-bank / dual-bank / GDFU), zonas temporales y retorno desde `bbs_lite` a imágenes convencionales `> 0xa8000` con feedback comunitario antes de unificar ambas imágenes en `zephcore.yml`.
- [ ] **Pruebas multiequipo y clientes físicos** (2 repetidores + Companion real `T1000-E` / móvil / web):
  - [x] Sincronización bidireccional básica entre 2 BBS autorizadas por LoRa real (validada entre Heltec V4.3 ↔ ThinkNode M1 en `869.618,500,7,5`: `82 s` / `262 s`, `128:LabSync(2)` en ambos).
  - [x] Reincorporación (`board.join`) y convergencia tras `mc.bbs.reset confirm` (**R06 validado en hardware real**): tras reducir `3,6 KiB` de pila, limpiar `discover_after = 0` y promover `Discover` activo a `Summary` al recibir `Discover` del par (`RepeaterBbsSync.cpp:370-377`), `M1` recuperó los 2 mensajes de `V4.3` en **`278 s`** (`128:LabSync(2)`, `error=-`) y publicó un 3.er mensaje que convergió en `V4.3` en **`213 s`** (`128:LabSync(3)`).
  - [x] Limpiar `link.discover_after = 0` en `bbsSyncReset()` (`zephcore/app/RepeaterBbsSync.cpp`) para evitar esperas de hasta `15 min` tras `reset` + `board.join` (resuelto en `RepeaterBbsSync.cpp:118`).
  - [x] Reducir uso de pila en `RepeaterBbsSync.cpp` (`digest()`, `Page`) y evitar `error=send` espurio en `reply` obsoletos (resuelto con `sharedForEachKey`/`sharedPage`/`sharedWants`, `631/631` host tests).
  - [x] Depurar el bloqueo a `~536 s` en Renode y validar casos bajo `< 512 s` en `tests/meshbench/test_bbs.py`: causa raíz identificada matemáticamente (`RTC1` de 24 bits de nRF52840 desborda a `512 s` tras el arranque y hace saltar `k_uptime_get()` `+131.072 s` = `2^32 / 32768 Hz` en todos los nodos Renode simultáneamente, no es fallo de firmware); ya pasaron **`bbs_lifecycle_isolation`**, **`bbs_private_no_public_leak`**, **`bbs_companion_dm`** y **`bbs_sync_pair`** (`436,67 s`).
  - [x] Ajustar el wrapper `pytest` de `tests/meshbench/test_esp32s3_mcuboot.py` en macOS: **PASSED (`1 passed in 1.46 s`)** usando `-serial null`, sondeo determinista de `SLOT1_END - 16` y aserciones booleanas (sin `difflib` de `pytest` sobre centinelas).
  - [x] Investigar el reinicio inesperado de Heltec V4.3 observado durante sincronización tras reset de par (y comportamiento de `usb_serial_jtag` en macOS tras `reboot` por software): mitigado tras recortar `3,6 KiB` de pila en `RepeaterBbsSync.cpp` (`42a0c026`, sin reinicios en las pruebas físicas posteriores de R06 y estrés) y documentada la espera de `18 s` antes de abrir `usb_serial_jtag` en macOS.
  - [x] Retirada de publicaciones compartidas desde origen, recuperación de ruta tras caída de salto intermedio y `private` sin fugas a `Public`: retirada desde origen y convergencia multi-enlace cubiertas en tests de host (`ZTC-BBS-SYNC-*`), y `private` validado en Renode (`bbs_private_no_public_leak`); los casos multi-barrido `> 512 s` en Renode quedan en `R9`.
  - Flujos BLE físicos completos en las 4 interfaces (terminal, web, móvil y módem `bbs_modem.conf`) más salas (`mc.room`): pospuestos para después de la release por decisión del usuario (ver §3.1).
- [ ] **Otras placas con reserva interna (solo si se decide promocionarlas; si no, siguen como repetidor estándar)**:
  - `Heltec V3` (8 MiB, `bbs_internal_8`) y ESP32 4 MiB (`XIAO S3/C3/C6`, `bbs_internal_4`).
  - `RAK4631` (`bbs_lite`) y resto de ESP32 16 MiB (`Heltec V4`, `Station G2`, `ThinkNode M9`, `Meshnology W12`).

### 1.2. CI y publicación
- [x] Arreglar **`ZTC-BBS-037`** en Linux GCC 13.3 `--sanitize` (`b6563f96`, `tests.yml` `49904033274` job `quick` en verde: **630/630**).
- [x] Pasar `build.yml` (`49891131129`) en verde tras la promoción de V4.3.
- [x] Subir la versión en `zephcore/CMakeLists.txt` (`1.19.0-ztc.2`) cuando se decida publicar, y comprobar que el flujo de publicación no sobrescribe la prerelease anterior (`RELEASE_NOTES_1.19.0-ztc.2.md` finalizada y `.github/workflows/build.yml:360-380` verificado con `keep=true` y tag nuevo `1.19.0-ztc.2`).

---

## 2. Optimizaciones técnicas aparcadas (cuando hagan falta)

- [x] **R10. Índice local paginado**. El candidato conserva ventanas acotadas en RAM y permite leer más de una ventana desde flash. Quedan las mediciones de latencia y desgaste en equipos reales.
- [ ] **Ahorro extra de SRAM en placas sin PSRAM**: ya se ahorraron `-5,1 KiB` compactando `wall.dat` en disco; si `Heltec V3` (93,57 % DRAM) necesitase más margen, quedarían `polls.dat`/`bulletins.dat` o `_bbs_peers`.
- [ ] **Multimedia BBS (`CONFIG_ZEPHCORE_REPEATER_BBS_MEDIA`)**: código conservado y excluido de distribución intencionadamente.
- [ ] **QEMU interactivo V4.3**: bloqueado por `usb_serial_jtag` + PSRAM + calibración PHY WiFi + SX1262 (útil solo para probar arranque/intercambio MCUboot).

---

## 3. Siguiente etapa (fuera de esta release)

### 3.1. Base y auditorías de seguridad (`odd/review-ledger.md`, T20–T26)
- [ ] Sincronización con upstream ZephCore siguiendo [ztc ADR 0031](../adr/ztc/0031-upstream-sync-and-fork-seams.md) y [UPSTREAM_SYNC.md](UPSTREAM_SYNC.md).
- [ ] Evoluciones de radio Meshtastic / LR11xx / LR2021 (GFSK y múltiples SF).
- [ ] Actualización por radio de repetidores nRF52 ([RADIO_OTA_STUDY.md](RADIO_OTA_STUDY.md), [ztc ADR 0043](../adr/ztc/0043-radio-firmware-update.md)): medir MCUboot + loader, versión real del bootloader Adafruit, PoC de enlace GFSK.
- [ ] Empates de slot al reenviar ([FORWARD_SLOT_TIE_STUDY.md](FORWARD_SLOT_TIE_STUDY.md), liquidraver/ZephCore#137): suelo de ventana a 16, luego sorteo determinista con vecinos conocidos (NADD) con ztc ADR; medir cuánto preámbulo necesita el CAD; decidir sobre repetidores ocultos entre sí.
- [ ] Revisar el comentario de `promicro_sx1262/board.conf` («10 dBm in, ~30 dBm at the antenna»): las medidas del E22-900M30S dan ≈17-21 dBm.
- [ ] **T20**: revisar `TLS_PEER_VERIFY_NONE` en MQTT.
- [ ] **T21**: tratamiento del fallo de entropía.
- [ ] **T22**: actualización de nombre y rol antes de comprobar la clave en `onNodeInfo`.
- [ ] **T23**: semilla del RTC al arrancar.
- [ ] **T24**: distinguir volumen vacío frente a error de lectura en datastore general antes de formatear.
- [ ] **T26 / Post-release físico**: flujos BLE físicos en las 4 interfaces + `mc.room`, archivo testigo en `/ext` de ThinkNode M1 fuera de `/ext/bbs`, fallo de montaje y cortes de alimentación durante `repair`/`reset`/compactación (además de huecos de matriz/CLI).

### 3.2. Simulación, MeshBench y banco HIL ([MESHBENCH_ROADMAP.md](MESHBENCH_ROADMAP.md))
- [ ] **R2**: determinar causa del fallo intermitente en control oficial de 3 nodos MeshCore.
- [ ] **R3–R5**: ejecutar 10+ tandas para medir tasa de estabilidad y promocionar casos estables a PRs/check obligatorio.
- [ ] **R6**: comparativa automática entre releases (`report.py`) en cada sync con upstream.
- [ ] **R7**: ampliar cobertura con duplicados, saturación de contactos/colas y flood vs. direct a escala.
- [ ] **R8**: `native_sim` + `libvirtualsx1262` para redes virtuales de 20+ nodos ([NATIVE_SIM_VIRTUAL_RADIO.md](NATIVE_SIM_VIRTUAL_RADIO.md)).
- [ ] **R9**: pruebas de estabilidad prolongadas (horas) controlando deriva de memoria y flash (requiere parchear el wrap de 24 bits en `NRF52840_RTC` de Renode para superar `512 s` simulados sin salto de `+131.072 s` en `k_uptime_get()`, y desbloquear los casos multi-barrido de `tests/meshbench/test_bbs.py`: `bbs_sync_reset_rejoin`, `bbs_sync_chain_3nodes`, `bbs_sync_route_recovery`, `bbs_sync_peer_revoke`, `bbs_sync_window_32`, `bbs_sync_mesh_4bbs`).
- [ ] **R10**: habilitar simulación para ESP32-S3, ProMicro y T1000-E.
- [ ] **R12**: primera ejecución real del banco HIL (`test_hil.py`, [HIL_BENCH.md](HIL_BENCH.md)) sobre placa física.
- [ ] Servidor MCP ligero sobre `tests/meshbench/` para ejecuciones rutinarias de regresión.
