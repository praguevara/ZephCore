# Criterios de calidad y promoción de releases (propuesta R4/R5)

Propuesta basada en las evidencias medidas hasta el 2026-12-20 (`r1`–`r10` en CI, `dev` `50542546631`, `#79` `6da6f168` y `#81` `4bc1d870`). **Nada de aquí es obligatorio aún para publicar** (`build.yml` sigue siendo independiente): requiere aprobación expresa del mantenedor.

## 1. Niveles de verificación

| Nivel | Suite / Caso | Evidencia actual | Propuesta |
|---|---|---|---|
| **Nivel 1 (candidatos a gate)** | `quick`: host `--sanitize`, littlefs, `test_bbs_layout.py`, `tests/harness_tests`, `tests/web/*.test.*` | `698/698` en `#81` (`703/703` en `#79`), `33/33` harness, `133/133` web | Obligatorio en PR y antes de release (R1 ya superado en `master`: `680/680`) |
| **Nivel 1 (candidatos a gate)** | `board_manifest.py check` | `48 manifests, 0 errors` | Obligatorio en PR |
| **Nivel 1 (candidatos a gate)** | `test_esp32s3_mcuboot.py` (QEMU V4.3) | `4/4 passed` en `11,3 s` (`overwrite`, `corrupt`, `truncated`, `second_boot_clean`) | Candidato a gate tras confirmar en Linux CI (`meshbench-esp32s3`) |
| **Nivel 2 (informativo estable)** | `test_relay.py`: `candidate`, `repeat`, `off`, `region_deny`, `persistence`, `collision_recovery`, `isolated`, `official`, `stable`, `upstream`, `previous`, `upstream_sync`, `chain`, `companion`, `remote_admin` | `9/9` en R3 (salvo `previous` 1x por truncado JSON, ya arreglado con `expect_json()`) | Informativo en despacho manual; candidato a promoción tras otra tanda R3 en verde |
| **Nivel 2 (informativo estable)** | `test_meshtastic_official.py` (`pair`, `relay`) | `2/2` en Linux (`dev`, `#81`) | Informativo en despacho manual |
| **Nivel 2 (informativo estable)** | `meshbench-bbs` (10 casos) y `meshbench-bbs-window` (`window_32`) | Separados `10 + 1 = 11`; `reset_rejoin` corregido en `#79` | Informativo hasta validar ambos jobs en CI |
| **Nivel 3 (no promover aún)** | `diamond`, `route_recovery` | `7/9` (empate de hueco LBT; `#73` NADD pendiente de placas) | Mantener informativo / estudio |
| **Nivel 3 (no promover aún)** | `mixed_chain`, `upstream_sync` (ocasional) | `8/9` en `r6`; `virtual-sx1262#14` (nodo oficial sordo antes de su primera TX) | Mantener informativo hasta arreglo upstream |
| **Nivel 3 (no promover aún)** | `interop`, `relayed_interop` | `6/9` y `4/9`; companion oficial 1.19.0 tarda 1–7 s en Renode (también entre dos oficiales 1.19.0) | Mantener informativo hasta medir en placas reales (Fase 16) |
| **Nivel 3 (no promover aún)** | `bbs_sync_chain_3nodes`, `bbs_sync_peer_revoke` en `dev` | Fallan en `dev` por colisión de nodos ocultos; pasan en `#79` (1 pasada) | Mantener informativo hasta repetir tras `#79` |

## 2. Invariantes duros por release

Ninguna release se aprueba si falla cualquiera de estos:

1. **Cero fugas de datos privados:** `bbs_private_no_public_leak` en verde.
2. **Cero corrupción de particiones:** `test_esp32s3_mcuboot.py` (`overwrite`, `corrupt`, `truncated`, `second_boot_clean`) sin modificar `bbs_data`, `NVS` ni `LittleFS` indebidamente.
3. **Cero omisiones inesperadas o falta de evidencia:** `report.py --check` sin casos `missing`, `unexpected skip` ni `infrastructure error`.
4. **Control roto invalida comparativa:** si `official` o `isolated` fallan, descartar la tabla `Candidate vs reference` de esa pasada.
5. **Excepciones explícitas:** toda excepción aceptada en una release se anota con responsable, enlace a evidencia/issue y fecha de revisión.

## 3. Presupuestos de referencia iniciales (borrador, RAK4631 `r9`)

Medidos con `report.py` sobre `r9` (`Portugal 868`, UF2 `2f9d6b47…2b11f`, `697344 B` UF2 — **no confundir con flash ELF**):

| Métrica | Valor observado (`r9`) | Presupuesto borrador |
|---|---:|---|
| Latencia `candidate` (1 salto, motor) | `1168 ms` (`1068 ms` en humo local) | `<= 2000 ms` |
| Delta vs `previous` (`1.19.0` / previa) | `+70 ms` (`-60 ms` en humo local), `+5120 B` UF2 | Revisar si `> +250 ms` o `> +16 KiB` ELF |
| Delta vs `upstream_sync` | `+40 ms` (`0 ms` en humo local) | Informativo |
| Duplicados en `candidate` / `chain` | `0` | `0` |
| Pérdidas en `candidate` / `chain` | `0` | `0` |
| `bbs_sync_window_32` (`500 kHz`, `0,1 %`) | `~5300 s` sim (cap `6600 s`, `180 min` job) | Sin errores (`error=-`) |

*Pendiente:* rellenar ELF Flash/RAM desde `firmware/memory.json` (ya emitido por `meshbench-build`) y definir si añadir CPU y máximo de pila.

## 4. Programación nocturna (R4, **no activada aún**)

Conforme a [MESHBENCH_ROADMAP.md](MESHBENCH_ROADMAP.md), MeshBench sigue en `workflow_dispatch` manual hasta que R3 sea estable y el mantenedor apruebe activar el cron. Propuesta para cuando se apruebe:

- PR: solo `quick` (ya activo) y, opcionalmente, `meshbench-esp32s3` (~2 min build + 11 s QEMU, filtrado por rutas).
- Nocturna (`03:00 UTC` en `dev`): `meshbench-relay`, `meshbench-mt-official`, `meshbench-bbs`, `meshbench-bbs-window` y `meshbench-esp32s3`, conservando artefactos 14 días.
- Release / cada `sync`: ejecutar los binarios exactos publicados (o fijar su SHA-256 en el registro del `sync`) y adjuntar la salida de `report.py`.
