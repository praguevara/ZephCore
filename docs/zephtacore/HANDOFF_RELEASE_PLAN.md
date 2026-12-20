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
| #81 | `ci/meshbench-phases-7-8` (`meshbench-ci-artifacts`) | este commit | Job de Meshtastic oficial, 10 arranques, estado y relevo |
| #79 | `feat/bbs-sync-low-priority` (`bbs-sync-low-priority`) | eea521a9 | Sincronización BBS cada 3 h. Tiene el bug de abajo |
| #73 | `feat/forward-slot-nadd` (su worktree local sigue en 9f0dad2c, desfasado) | f50acfca | NADD. Solo simulación |
| #80 | `feat/hidden-pair-deferral` (`hidden-pair-deferral`), borrador sobre #73 | b37c4273 | HPD: falla su propio caso. No fusionar |

`fork/dev` ha avanzado a 6305f8dc (trabajo de otra sesión); las ramas salen de 2a5e760d y hay que rebasarlas y
releer el diff.

## Decisiones pendientes (preguntadas, sin respuesta)

1. **¿Arreglar en #79 la ronda BBS perdida tras reiniciar un par?** Recomendado: sí.
2. **¿Qué hacer con `interop` y `relayed_interop`?** Recomendado: seguir exigiendo la entrega, marcar como fallo
   conocido solo la confirmación a tiempo y abrir issue en MeshBench (pública: necesita permiso). Alternativas: dejarlos
   en rojo, o perfilar el firmware oficial en Renode antes de decidir.

## Bug de firmware sin arreglar (#79, `reset_rejoin`)

En `zephcore/app/RepeaterBbsSync.cpp`: A tiene una petición a B sin contestar (B se reinicia). B vuelve y envía
`Discover`; A contesta y aprende la ruta. Después caduca la petición vieja, `bbsSyncLoop` pone `path_len` a
`OUT_PATH_UNKNOWN` y A ignora el `Summary` de B. Con #79 la ronda no se repite hasta 15 min-3 h.

Arreglo propuesto, **sin escribir ni probar**: en el caso `Discover` de `bbsSyncRequest`, si la petición activa es a
ese par (hoy solo se mira cuando su op es `Discover`), descartarla también con las demás ops y reiniciar la ronda desde
`Summary` con el estado de `pull` a cero (si no, queda un cursor viejo). Añadir test de host `ZTC-*` en
`tests/unit/ztc_bbs_tests.cpp`, contrastar con upstream y repetir `bbs_sync_reset_rejoin` en local (~40 min).

## Qué falta para cerrar las fases 7 y 8

- Las dos decisiones de arriba.
- `bbs_sync_window_32`: necesita ~5300 s y el test da 3000 (`tests/meshbench/test_bbs.py`, que #79 reescribe).
  El job de BBS dura 2 h 50 en `dev` y en #79 llega al límite de 240 min: subirlo o separar `window_32`.
- El límite de 60 min del job relay (este PR) aún no se ha ejecutado.
- `diamond`, `route_recovery`: dos repetidores en el mismo hueco; es lo que aborda #73. `diamond_known` (#73) necesita
  job propio (33-50 min) antes de fusionar.
- `chain_3nodes`, `peer_revoke`: fallan en `dev`, pasan en #79 (una sola pasada; no darlo por cerrado).
- Sin causa: `mixed_chain` (repetidor oficial reenvía 5,4 s tarde) y `previous` (JSON cortado, una vez).
- Soak de master en Ubuntu, sin verificar.
- Después: fases 10-17; `discover` al arrancar tras probar NADD en aire; pruebas con las 3 placas al final; en las notas
  de release, que los repetidores instalados conservan sus intervalos de anuncio; limpiar worktrees y `build*/`.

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
