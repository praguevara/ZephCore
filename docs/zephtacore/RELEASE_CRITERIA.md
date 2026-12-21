# Criterios de calidad y promoción de releases (R4/R5)

Reglas acordadas sobre la evidencia medida hasta el 2026-12-21 (`r1`–`r10`, `#79` `4381f2ce`, `#81` `4bc1d870` y `#82` [`50804987292`](https://github.com/xejarque/ZephtaCore/actions/runs/50804987292)).

## 1. Dos niveles simples

| Nivel | Suites | Evidencia (`#82` `50804987292`) | Política |
|---|---|---|---|
| **Obligatorio** | `quick`: host `--sanitize`, littlefs, `test_bbs_layout.py`, `harness_tests`, web, `board_manifest.py check` | **OK** (`1m11s`; `48 manifests, 0 errors`, `36/36` harness, `133/133` web) | Bloquea PR y release |
| **Obligatorio** | `meshbench-esp32s3` (QEMU Heltec V4.3: `overwrite`, `corrupt`, `truncated`, `bad_header`, `second_boot_clean`) | **5/5 OK** (`5m31s` build+QEMU) | Bloquea PR y release (protege `bbs_data`, `NVS` y `LittleFS`) |
| **Informativo** | `meshbench-relay` (23 casos), `meshbench-mt-official` (4 casos), `meshbench-bbs` (6 casos), `meshbench-bbs-multi` (4 casos), `meshbench-bbs-window` (`window_32`) | `relay` **22/22 OK** (`38m28s`), `mt-official` **4/4 OK** (`7m01s`), `window_32` **OK** (`58m57s` con `preferReply()`), `bbs` 5/5 completados OK (ahora repartidos `6 + 4 + 1 = 11`) | Se ejecuta en nocturna y antes de release; **no** bloquea hasta validar en placas reales (`diamond`/`route_recovery`, `virtual-sx1262#14` e `interop` 1.19.0) |

## 2. Invariantes duros por release

Ninguna release se publica si falla cualquiera de estos:

1. **Cero fugas de datos privados:** `bbs_private_no_public_leak` en verde.
2. **Cero corrupción de particiones:** `meshbench-esp32s3` (5/5) sin alterar `bbs_data`, `NVS` ni `LittleFS` indebidamente.
3. **Cero omisiones inesperadas:** `report.py --check` sin casos `missing`, `unexpected skip` ni `infrastructure error`.
4. **Control roto invalida comparativa:** si `official` o `isolated` fallan, descartar `Candidate vs reference` de esa pasada.
5. **Excepciones explícitas:** toda excepción se documenta con enlace a evidencia/issue y fecha de revisión.

## 3. Presupuestos de revisión (RAK4631)

| Métrica | Referencia (`r9` / `#81` / `#82`) | Umbral de revisión |
|---|---:|---|
| Latencia `candidate` (1 salto, motor) | `1068–1168 ms` | `<= 2000 ms` |
| Delta vs `previous` | `+70 ms` (`r9`), `-50 ms` (`#81`) | Revisar si `> +250 ms` o `> +16 KiB` ELF |
| Duplicados / pérdidas en `candidate` y `chain` | `0 / 0` | `0 / 0` |
| `bbs_sync_window_32` (`500 kHz`, `0,1 %`) | **OK en `58m57s`** (`#82`, cap `6600 s`) | Sin errores (`error=-`) |

*Nota:* CPU y máximo de pila no se reportan aún en emulación; el firmware ya expone heap vía `get zc.info` y estadísticas detalladas con `CONFIG_ZEPHCORE_MEM_STATS=y` (desactivado por defecto).

## 4. Programación nocturna (R4)

Activada en [meshbench-nightly.yml](../../.github/workflows/meshbench-nightly.yml) (`03:00 UTC` sobre `dev`, `soak=false` por defecto porque la ronda 4 de `soak` colisiona con el advert periódico de `Bob`). Nota: GitHub solo dispara `schedule:` una vez fusionado en la rama por defecto.
