# Relevo: plan de validación de releases (2026-12-20)

Para quien continúe el trabajo. Rama con este documento: `ci/meshbench-phases-7-8` (PR #81, remoto `fork` =
xejarque/ZephtaCore). Worktree local: `.claude/worktrees/meshbench-ci-artifacts`.

Leer en este orden: este documento, [RELEASE_TEST_STATUS.md](RELEASE_TEST_STATUS.md) (fases, resultados de CI y
causas), [MESHBENCH.md](MESHBENCH.md) (cómo ejecutar), `AGENTS.md`.

El plan completo está en `docs/zephtacore/RELEASE_TEST_PLAN.md` del checkout principal, **sin versionar**: no editarlo
ni hacer commit de él. La numeración 7-17 es la de la tabla de fases de RELEASE_TEST_STATUS.md.

## Encargo y reglas del usuario

- Implementar el plan entero. Decisión vigente: cerrar las fases 7 y 8 (`dev` en verde con todo en CI y los 10
  arranques), **sin más cambios de firmware sin preguntar**, y documentarlo todo en el proyecto y en memoria.
- Responder en español. No dar nada por supuesto: preguntar con la herramienta interactiva, no con opciones en texto.
- Los tests reflejan el mundo real: no esquivar colisiones ni casos difíciles. Si el fallo es nuestro se arregla el
  firmware (preguntando antes); si no, issue o PR upstream (pedir permiso antes de publicar).
- Iterar en local y una pasada de CI por PR al cerrar. No cancelar pasadas en curso. Sin simulaciones en paralelo.
- Preset prioritario: Portugal SF7/BW62.5.
- No fusionar nada sin aprobación expresa. #73, #79, #80 y #81 **no** están aprobados.
- Tope de tiempo a los subagentes que lancen simulaciones.

## PR abiertas de este trabajo

| PR | Rama (worktree en `.claude/worktrees/`) | Cabeza | Estado |
|---|---|---|---|
| #81 | `ci/meshbench-phases-7-8` (`meshbench-ci-artifacts`) | este commit (local; remoto en 9d56899a) | `expect_json()`, split `meshbench-bbs-window`, métricas R6 en `report.py`, tests negativos MCUboot V4.3, evidencia R9 y estado |
| #79 | `feat/bbs-sync-low-priority` (`bbs-sync-low-priority`) | 6da6f168 (local, sin subir; remoto en eea521a9) | Sincronización BBS cada 3 h + arreglo `reset_rejoin` y `ZTC-BBS-SYNC-012` |
| #73 | `feat/forward-slot-nadd` (su worktree local sigue en 9f0dad2c, desfasado) | f50acfca | NADD. Solo simulación |
| #80 | `feat/hidden-pair-deferral` (`hidden-pair-deferral`), borrador sobre #73 | b37c4273 | HPD: falla su propio caso. No fusionar |

`fork/dev` ha avanzado a 6305f8dc (trabajo de otra sesión); las ramas salen de 2a5e760d y hay que rebasarlas y
releer el diff.

## Decisiones pendientes (preguntadas, sin respuesta)

1. **Arreglar en #79 la ronda BBS perdida tras reiniciar un par:** aprobado por el usuario y hecho en local (`6da6f168`,
   `703/703` host tests, `bbs_sync_reset_rejoin` `1 passed` en 2535,17 s). Pendiente de push/CI.
2. **¿Qué hacer con `interop` y `relayed_interop`?** Aplazado por el usuario para el final. Opciones originales: seguir
   exigiendo la entrega y marcar como fallo conocido solo la confirmación a tiempo con issue en MeshBench, dejarlos en
   rojo, o perfilar el firmware oficial en Renode antes de decidir.

## Bug de firmware arreglado en local (#79, `reset_rejoin`, `6da6f168`)

En `zephcore/app/RepeaterBbsSync.cpp`: A tiene una petición a B sin contestar (B se reinicia). B vuelve y envía
`Discover`; A contesta y aprende la ruta. Después caduca la petición vieja, `bbsSyncLoop` pone `path_len` a
`OUT_PATH_UNKNOWN` y A ignora el `Summary` de B. Con #79 la ronda no se repite hasta 15 min-3 h.

Arreglo en `6da6f168` (sin subir): `Pull` pasa a `bbs::sync::Pull` (`BbsSync.h`) con `restart(link_index)`, que pone a
cero paginación y fragmentos y reinicia en `Summary`. `bbsSyncRequest()` lo llama para cualquier petición activa hacia
el par que envía `Discover`. Test `ZTC-BBS-SYNC-012` en `tests/unit/ztc_bbs_tests.cpp` (`703/703 passed`) y
`bbs_sync_reset_rejoin` en local (`1 passed`, 42 min, sin trazas `ZTCDBG` ni prueba en placas).

## Qué se ha completado de forma autónoma (2026-12-20)

- `#79` (`6da6f168`, local): arreglo `reset_rejoin` con `bbs::sync::Pull::restart()`, `ZTC-BBS-SYNC-012` (`703/703` host) y `bbs_sync_reset_rejoin` local en verde (`2535,17 s`, UF2 `98ea0ea2…43be6`).
- `#81` (`27382145`): `extract_json_object()`/`expect_json()` en `test_relay.py` (y reutilizado en `test_meshtastic_official.py`) con tests unitarios; `bbs_sync_window_32` separado en `meshbench-bbs-window` (`timeout-minutes: 180`, `max_sim_s=6600`, reparto `10 + 1 = 11` y YAML validados). Humo local: `candidate` y `previous` pasan; `upstream_sync` reprodujo `virtual-sx1262#14` en Bob oficial (`recv=0`).
- `#81` (`b3d5279a`): métricas **R6** en `report.py` (`previous`/`upstream_sync` en comparativa, `Unique / Dups / Losses / Forwards / P50-P95-P99 / FW-engine clock / Wall s`, tabla por mensaje/dirección de companion, ELF vs UF2 explícito), `33/33` tests de harness y probado sobre `r9` y la pasada de humo.
- `#81` (`e6282e3b`): tests negativos de MCUboot ESP32-S3 (`corrupt`, `truncated`, `second_boot_clean_slot1`), `4 passed in 11.27 s` en Heltec V4.3 `--sysbuild`.
- Causas confirmadas en artefactos de CI: `previous` (truncado por `expect(log, '"uptime_secs"')`) y `mixed_chain` `r6` (TX de `Relay2` a `64510 ms` fue su advert de arranque de 127 B con `recv=0`: `virtual-sx1262#14`).
- Evidencia **R9** (wraps de RTC1): `window_32` (`3159 s`, 6 wraps), `reset_rejoin` fix (`2520 s`, 4 wraps), `bbs6631 reset_rejoin` (`1421 s`, 2 wraps).
- Checks en `#81`: `48 manifests, 0 errors`, `33/33` harness, `133/133` web, `698/698` host.

## Qué falta / decisiones para revisar con el usuario

- **Decisión `interop` y `relayed_interop`:** aplazada para el final (seguir exigiendo entrega + marcar timeout de confirmación como fallo conocido e issue en MeshBench, o dejar en rojo, o perfilar el companion oficial 1.19.0 en Renode).
- **Push y CI de `#79` (`6da6f168`) y `#81`:** aún en local; decidir si subirlos, rebasarlos sobre `fork/dev` (`6305f8dc`, sin conflictos) y lanzar una pasada de `tests.yml` en cada uno (`meshbench-bbs-window` + `meshbench-bbs` + `meshbench-relay` de 60 min + `meshbench-esp32s3` de 4 tests).
- **Solape menor `#79` vs `#81`:** `#81` cambia `max_sim_s=6600` en `tests/meshbench/test_bbs.py` (que `#79` también modifica). Avisar en las descripciones de las PR.
- **Soak de `master` en Ubuntu** y **`diamond`/`route_recovery`** (NADD `#73`, `diamond_known` necesita job propio antes de fusionar).
- **Sin cubrir en simulación:** CPU/máximo de pila en R6, pruebas de 8/24/72 h, redes de 20+ nodos (R8), criterios obligatorios R4/R5, y las pruebas con las 3 placas físicas al final.

## CI y diagnóstico local

Pasadas analizadas: `dev` 50542546631, #79 50542341676, #81 50542701375. Todas terminadas; no queda ninguna en curso.

`gh workflow run tests.yml --ref <rama> [-f repeats=true|-f soak=true]` (otra pasada en la misma rama cancela la
anterior).

Laboratorio MeshBench de macOS usado en local (temporal, puede haber desaparecido; si no, `prepare.sh`):
`/private/tmp/claude-503/s/702743103947/scratchpad/bbs-low-priority/lab` (con `venv`). Las sondas de este diagnóstico
están al lado, en `../ci78/` (`rep79/` BBS con trazas, `interop/`). Variables: `ZTC_LAB`, `ZTC_UF2`,
`ZTC_COMPANION`, `ZTC_BBS_UF2`; las imágenes salen de los artefactos de CI. Copiar todo `tests/meshbench/` (también
`*.cs` y `rtc.repl`) si se usa una copia modificada del arnés.

Experimento de `interop`: Bob oficial tarda ~2,7 s también con 25 s de silencio previo (no es el guardado de
contactos), y dos companions oficiales entre sí tardan lo mismo y pierden la confirmación del tercer mensaje.
