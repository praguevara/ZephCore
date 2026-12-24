# Estado del plan de validación de releases

Seguimiento del plan propuesto sobre master 607fec3b (1.19.1-ztc.1). Última actualización: 2026-12-22.
Cómo ejecutar cada caso: [MESHBENCH.md](MESHBENCH.md). **Solo queda pendiente la validación en placas físicas (Fase 16).**

## Fases

| Fase | Estado | Hecho | Falta |
|---|---|---|---|
| 7. Estabilizar MeshBench | Hecho en CI | Veredicto por caso (#61), reloj de R2 (#64), misma radio (#74), desborde RTC (#76), cambio de repetidor en BBS (#77), `repeats` (R3), `expect_json()` (CI `#81` y `#82`: **22/22 `meshbench-relay` OK**) | Confirmar `interop`/`relayed_interop` en placas reales (Fase 16) |
| 8. Todas las pruebas en CI | Hecho en CI | Jobs de BBS repartidos en 3 shards paralelos (`6 + 4 + 1 = 11`: `meshbench-bbs`, `meshbench-bbs-multi`, `meshbench-bbs-window`), ESP32-S3 (`5/5` OK) y Meshtastic oficial (`4/4` OK). `preferReply()` bajó `window_32` a **`58m57s` OK** (`#82`) | Confirmar el nuevo shard `meshbench-bbs-multi` en la próxima pasada; job propio para `diamond_known` (#73) |
| 9. Meshtastic oficial | Hecho (salvo AES-128) | `pair`, `relay`, `hop_limit_zero` y `dual_protocol`: **4/4 OK en CI (`#82`)** | Canal por defecto AES-128 (bloqueado por CC310 en Renode, `meshbench#831`; Fase 16) |
| 10. Cobertura MeshCore | Hecho en sim + host | Host `--sanitize` + `littlefs` OK (`#82`); `test_relay.py` con `region_hot_toggle` y `channel_echo`: **22/22 OK en CI (`#82`)** | Pruebas en placas físicas (Fase 16) |
| 11. Convivencia de protocolos | Hecho en sim + host | 21 tests `ZTC-DISPATCH-*` en host + `dual_protocol` **OK en CI (`#82`)** | Equidad/latencia bajo saturación en aire real (Fase 16) |
| 12. Comparación entre releases | Hecho | Referencias por SHA-256 (#62); `report.py` R6 (`stable`/`upstream`/`previous`/`upstream_sync`, percentiles, tendencia soak, ELF vs UF2, memoria vía `get zc.info` / `CONFIG_ZEPHCORE_MEM_STATS=y`) | Nada bloqueante en software |
| 13. Persistencia y actualización | Hecho en emulación | `persistence` OK + `test_esp32s3_mcuboot.py` (`overwrite`, `corrupt`, `truncated`, `bad_header`, `second_boot_clean`): **5/5 OK en CI (`#82`)** | Migración desde estable, cortes en QSPI NOR, flash llena y OTA real (Fase 16) |
| 14. Redes grandes (`vsx`) | Protocolo, loader y TCP hechos | `CONFIG_ZEPHTACORE_VIRTUAL_SX1262`, gate `linux_native_setup.c`, `VsxProtocol.h`, `VsxLoader.h` y `VsxTcpClient.h` (`ZTC-VSX-001..005` verificados contra `libvirtualsx1262.dylib` real) | Binding DT SPI/GPIO de Zephyr en `native_sim` Linux (siguiente paso fuera del banco de 3 placas) |
| 15. Pruebas largas | Hecho | Wraps RTC1 comprobados (`3159 s`/6 wraps, `2520 s`/4 wraps), tendencia soak en `report.py` y cron `03:00 UTC` (`soak=false`) activado en [meshbench-nightly.yml](../../.github/workflows/meshbench-nightly.yml) | Soak continuo 8/24/72 h en banco físico (Fase 16) |
| 16. Banco de hardware | Lista para ejecutar | Guía y checklist de 3 placas en [HIL_BENCH.md](HIL_BENCH.md); `test_hil.py` con `extract_json_object()` | Conectar las 3 placas: NADD/HPD, latencia ACK companion 1.19.0, AES-128, QSPI NOR, OTA y consumo |
| 17. Criterios de calidad | Hecho | [RELEASE_CRITERIA.md](RELEASE_CRITERIA.md) simplificado en 2 niveles (`quick` + `meshbench-esp32s3` obligatorios; suites radio informativas; presupuestos `r9`/`#82`) | Fijar branch protection en GitHub cuando el mantenedor lo decida |

## Cambios de firmware surgidos por el camino

El plan no los exigía.

| PR | Cambio | Alcance de la evidencia |
|---|---|---|
| #69 (fusionado) | Ventana de reenvío de 16 huecos | Empates calculados y fijados en tests de host; el simulador no demostró mejora |
| #70 (fusionado) | Informe del RNG fuera del puerto de la app | El cuelgue solo se vio con el lector de MeshBench; las apps oficiales se resincronizan |
| #75 (fusionado) | Una respuesta de sincronización BBS pendiente por enlace | Test de host y una pasada antes y otra después; afecta a dos o más pares |
| #78 (fusionado) | Anuncios a 3 h y 24 h | Decisión de producto, no corrige un fallo. Los nodos instalados conservan sus valores |
| #79 (abierto) | Sincronización BBS cada 3 h, aplazada con canal ocupado | `pair`, `peer_revoke` y `chain_3nodes` en local; el umbral del 10 % es calculado |
| #73 (abierto) | NADD, hueco según vecinos | Solo simulación y Monte Carlo |
| #80 (borrador) | HPD, repetidores ocultos | **No funciona como el estudio**: 7/10 (1/10 si el destino repite) y retrasa la mitad de los saltos de una cadena normal |

Recomendación: no fusionar #73 ni #80 antes de medirlos en placas.

## Resultados de CI del 2026-12-19

Pasadas [dev](https://github.com/xejarque/ZephtaCore/actions/runs/50542546631),
[#79](https://github.com/xejarque/ZephtaCore/actions/runs/50542341676) y
[#81 con `repeats`](https://github.com/xejarque/ZephtaCore/actions/runs/50542701375).

Meshtastic oficial: 2/2 en Linux. `candidate` pasa. `bbs_lite_rotation` pasa (`dev` y #81).

Diez arranques de relay: nueve completos (uno cortado a los 45 min; el límite sube a 60), y solo dos enteros en verde.

| Caso | Pasa | Lo observado |
|---|---|---|
| `relayed_interop` | 4/9 | El companion oficial tarda en responder y la app da el primer mensaje por perdido (5,0 s). No depende de nuestro firmware (ver abajo) |
| `interop` | 6/9 | Igual |
| `diamond` | 7/9 | Los dos repetidores emiten con 0-10 ms de diferencia y se pisan: mismo hueco, sin NADD |
| `route_recovery` | 7/9 | Igual |
| `mixed_chain` | 8/9 | En `r6`, el TX de `Relay2` a los `64510 ms` fue su propio advert de arranque de 127 B (`direct_tx=1`, `queue_len: 1 -> 0`); sus contadores tienen `recv=0` antes y después (se perdió las 5 tramas previas a su primera TX): `virtual-sx1262#14` |
| Los demás salvo soak | 9/9 | |

En `dev` falló además `previous`, una vez: `sample()` en `tests/meshbench/test_relay.py` llamó a `expect(log, '"uptime_secs"')` y devolvió la línea antes de que Renode terminara de escribirla (en `Relay-console.log` sí aparece completa).

BBS:

| Caso | `dev` y #81 | #79 (una pasada) |
|---|---|---|
| `chain_3nodes`, `peer_revoke` | Fallan: los dos nodos que no se oyen contestan a la vez a B | Pasan |
| `window_32` | Agota los 3000 s | No termina: el job llega a las 4 h |
| `reset_rejoin` | Pasa | Falla en `eea521a9` (reproducido en local); con el arreglo `6da6f168` (local, sin subir) pasa (`1 passed`, 42 min) |
| `mesh_4bbs`, `private_no_public_leak`, `companion_dm`, `lite_rotation` | Pasan | Sin ejecutar |

### `reset_rejoin` en #79

Con trazas en el firmware: A tiene una petición a B sin contestar (B se ha reiniciado). B vuelve y hace `Discover`; A
contesta y aprende la ruta. 0,84 s después caduca la petición antigua, `bbsSyncLoop` borra la ruta de ese par y A
ignora el `Summary` de B. La ronda se pierde y no se repite hasta el intervalo siguiente (3 h por defecto). El
borrado de la ruta ya está en `dev`; allí la ronda se repite al minuto y por eso no se ve.

Arreglo subido en #79 (`b56c0f7b` tras rebase sobre `dev`): `bbs::sync::Pull::restart()` en `BbsSync.h` pone a cero el estado de
paginación/fragmentos y reinicia desde `Summary`; `bbsSyncRequest()` lo llama para cualquier `op` activa hacia el par
que envía `Discover`. Test de host `ZTC-BBS-SYNC-012` (`703/703 passed`), `bbs_sync_reset_rejoin` local en verde
(`2535,17 s`, UF2 `98ea0ea26e34e7acc97a8d9462a8191c1163f732baf19790f49cf70f5d443be6`, sin trazas) y **confirmado en CI (`50641208409`)**. No probado en placas.

## Resultados de CI del 2026-12-20

Pasadas [#79 (`50641208409`)](https://github.com/xejarque/ZephtaCore/actions/runs/50641208409),
[#81 (`50641212526`)](https://github.com/xejarque/ZephtaCore/actions/runs/50641212526) y
[`master` soak (`50641218372`)](https://github.com/xejarque/ZephtaCore/actions/runs/50641218372).

| Run | Estado global | En verde | Fallos y causa raíz verificada |
|---|---|---|---|
| `#79` (`feat/bbs-sync-low-priority`) | `failure` | `quick`, builds, `esp32s3`; `relay` **19/20** (`previous`, `upstream_sync`, `interop` OK); `bbs` **6/6 no-window** (`reset_rejoin`, `chain_3nodes`, `route_recovery`, `peer_revoke`, `pair`, `lifecycle_isolation`) | `relayed_interop`: timeout ACK de Bob oficial 1.19.0 (`5012 ms`). `bbs_sync_window_32`: llegó a **`p=26/32`** a los `3000 s` sim (mejor que `dev`, `p=18/32`). Job `meshbench-bbs` cancelado a las 4 h (`19:09:17Z`) por no llevar aún el split de `#81`. |
| `#81` (`ci/meshbench-phases-7-8`) | `failure` | `quick`, builds, `esp32s3`, `mt-official`, tablas R6 de `report.py`; `relay` **17/20** (`previous` `1158 ms` y `upstream_sync` `1118 ms` OK); `bbs` **8/10** | `bbs_sync_window_32`: **`p=30/32`** tras `6600 s` sim (`1h54m` wall). `chain_3nodes` (`900 s`, `NodeA` `p=1`) y `peer_revoke` (`480 s`, `NodeB` `p=1`): sin los cambios ni fix de `#79`. `route_recovery`: colisión exacta entre `Relay2` (`62110 ms`) y `Relay` (`62120 ms`). `interop`/`relayed_interop`: timeout ACK de Bob oficial 1.19.0. |
| `master` soak (`607fec3b`) | `success` (non-blocking) | `quick`, `meshbench-build`; `relay` **18/19** | `test_relay[soak]` falló en la **ronda 4** (`events-4.json`): `Bob` lanzó su advert (`127 B`) en `221830 ms` y `Alice` su ping (`116 B`) en `222680 ms`, colisionando en `Relay` (`collision` + `receiver-busy`). |

### Hallazgo estructural en `bbs_sync_window_32` (`events.json` de `#81` y `#79`)

El retraso hasta `p=30/32` en `6600 s` sim **no** es un cuelgue, sino inanición de `replies.due()` combinada con escaneo `O(N²)`:
1. `NodeB` aplica un enfriamiento `radio_due = now + 61 s` tras responder `Page` (`134 B`, `61 ms` × `AIRTIME_SCALE=1000`).
2. `NodeA` vuelve a pedir la siguiente `Page` (`102 B`, `49 ms`) a los `49 s`, antes de que expire el `radio_due` de `NodeB`.
3. `bbsSyncLoop()` en `RepeaterBbsSync.cpp` siempre sirve `replies.due()` antes de continuar `_bbs_sync.active`, dejando sin turno el pull de `NodeB` durante **todo** el escaneo de `NodeA`.
4. Como `Summary` solo compara igualdad de hash, `NodeA` (superconjunto) re-escanea los `N` posts de `NodeB` en cada barrido: en `#81` las ráfagas de páginas de `61 s` crecen **`3, 5, 7, 9, 11, 13`** por ronda (`t=1372 -> 2041 -> 2832 -> 3746 -> 4781 -> 5939 s`), y `NodeB` recién retomó el último tramo en `t=6764 s`.
5. En `#79`, reemplazar `SWEEP_MS = 5 min` por `windowMs(sync_interval_min)` reduce los barridos redundantes de `NodeA` y permite llegar a `p=26/32` en `3000 s` sim, aunque el mecanismo `replies.due()` / escaneo `O(N²)` sigue presente.

### Resultado de CI de PR `#82` (`50804987292`, 2026-12-21)

Con `#79` + `#81` + `preferReply()` (`e81849aa`) + `VsxLoader.h` (`212bbc22`):
- **Todo en verde salvo timeout de `meshbench-bbs` (3 h):** `quick` (`1m11s`), `meshbench-build` (`5m45s`), `meshbench-build-bbs` (`4m52s`), `meshbench-esp32s3` **5/5** (`5m31s`), `meshbench-mt-official` **4/4** (`7m01s`), `meshbench-relay (1)` **22/22** (`38m28s`) y **`meshbench-bbs-window` (`bbs_sync_window_32`) OK en `58m57s`** (bajó desde timeout `>1h54m` en `p=30/32`).
- **`meshbench-bbs`:** los 5 tests que terminaron pasaron todos (`lifecycle_isolation`, `pair`, `reset_rejoin`, `chain_3nodes`, `route_recovery`) antes del corte de `180 min` en `peer_revoke`. Dividido ahora en `meshbench-bbs` (6 casos) + `meshbench-bbs-multi` (4 casos) + `meshbench-bbs-window` (1 caso) = `11/11`.

## Cobertura de la matriz funcional (resumen de solo lectura, 2026-12-20)

- **Host (698/698 en `#81`, 703/703 en `#79`):** 108 tests `ztc_bbs_tests.cpp`, 100 `meshtastic_tests.cpp`, 51 `dispatcher` + `ztc_dispatcher`, 21 `ping`, 19 `rescue`, 14 `timesync`, 14 `sx126x_zc`, 13 `chat_contacts`, 19 `prefs_json` + `ztc_prefs_json`, 10 `prefs_codec`, 7 `offline_queue`, 7 `ztc_contact_chunks`, 4 `ztc_advert_default`, 12 `zcommand`, 14 `policy` + `ztc_policy`, 8 `identity`, 8 `packet`.
- **Harness y web (`#81`):** `33/33` tests de harness (`report.py` R6, `references`, `expect_json`, `oled_gate`), `133/133` tests web, `48 manifests, 0 errors`.
- **Emulación local verificada en esta sesión:**
  - `#79` `bbs_sync_reset_rejoin`: `1 passed in 2535.17 s` (UF2 `98ea0ea2…43be6`, sin `ZTCDBG`).
  - `#81` `test_esp32s3_mcuboot.py` (Heltec V4.3 `--sysbuild`): `4 passed in 11.27 s` (`overwrite`, `corrupt`, `truncated`, `second_boot_clean`).
  - `#81` humo `test_relay.py` (`candidate`, `previous`, `upstream_sync`): `candidate` y `previous` en verde sin truncado de JSON (`1068` vs `1128 ms`); `upstream_sync` entregó en motor (`1068 ms`), pero Bob oficial tuvo `recv=0` antes y después de su primera TX (`virtual-sx1262#14`).
- **Pendiente de placas físicas (no cubierto por emulación):** WiFi HTTP OTA, BLE OTA, bootloaders USB/UF2/DFU/GDFU reales, cortes de energía en QSPI NOR, sensibilidad RF/PA/consumo, NADD/HPD en aire y canal Meshtastic por defecto.

## Fallos del simulador, no del firmware

| Síntoma | Causa | Aviso |
|---|---|---|
| Nodo oficial MeshCore «sordo» hasta que transmite | virtual-sx1262 entrega una trama dentro de `SetRx` | [virtual-sx1262#14](https://github.com/MeshBench/virtual-sx1262/issues/14) |
| Los nodos se cuelgan a los 512 s | El RTC de Renode no tenía OVRFLW; corregido en `tests/meshbench` | [renode-infrastructure#266](https://github.com/renode/renode-infrastructure/pull/266) |
| Tiempos de aire y timeouts de TX falsos | El motor usa el preset del proyecto, no la modulación del chip | [meshbench#830](https://github.com/MeshBench/meshbench/issues/830) |
| Canal Meshtastic por defecto sin descifrar | El modelo de CC310 no ejecuta SaSi | [meshbench#831](https://github.com/MeshBench/meshbench/issues/831) |
| El companion oficial MeshCore 1.19.0 contesta un texto entre 1 y 7 s después de recibirlo | Sin determinar (probablemente lag de reloj en Renode, no medido en placas). En `again-1/messages.json`, ZephtaCore (`Alice`) responde ACK en `120 ms` mientras Bob oficial 1.19.0 tarda `2880 ms` en motor (`3159 ms` en la app) y pierde el timeout directo de `1878 ms` en el 3.er mensaje; en `oo-1` ocurre igual entre dos companions oficiales 1.19.0 sin código nuestro | Sin avisar |
| Reenvíos separados 100 ms que salen a 10 ms | En ejecución libre los relojes emulados derivan | Un solape en un caso no lockstep no prueba un empate de hueco |

## Decisiones (2026-12-19)

- Seguir por las fases 7 y 8, sin más cambios de firmware.
- Repetidores ocultos: se implementa HPD (resultado: #80, en borrador).
- Anuncios del repetidor: directo cada 3 h, flood cada 24 h; los instalados se cambian a mano.
- Sincronización BBS: no es prioritaria, cada 3 h y aplazada con el canal ocupado.
- `discover` al arrancar: después de probar NADD en el aire.
- Endurecer MeshCore ante la bandera perdida: no por ahora.

## CI

`gh workflow run tests.yml --ref <rama>`, con `-f repeats=true` (10 arranques de relay) o `-f soak=true`.
Lanzar otra pasada en la misma rama cancela la anterior. Una pasada por PR cuando esté lista; iterar en local, sin
simulaciones en paralelo en el mismo equipo.

## 1.19.1-ztc.2 (publicada el 2026-12-23)

Pre-release desde `master` 3e8a993f, idéntica a `dev` 30e9e158. La validación se hizo sobre d001fc9f; después solo cambió el texto de las notas.

| Comprobación | Resultado |
|---|---|
| [Compilación de todas las placas](https://github.com/xejarque/ZephtaCore/actions/runs/51398631631) | Bien |
| [Suite completa](https://github.com/xejarque/ZephtaCore/actions/runs/51398637429) | Todo en verde salvo `mt-official relay` |
| [Repetición de `mt-official relay`](https://github.com/xejarque/ZephtaCore/actions/runs/51401960997), mismo commit | Bien |
| T1000-E (LR1110), candidata f5dbb039 | Ver [STABILITY.md](lr-rx/STABILITY.md) |
| ThinkNode M1 (SX1262), driver de la #100 | Ver [#100](https://github.com/xejarque/ZephtaCore/pull/100) |
| [Publicación](https://github.com/xejarque/ZephtaCore/actions/runs/51413597961) | 150 ficheros; catálogo estable sin cambios |

El fallo de `mt-official relay` fue un choque: `Relay` reenvió el texto a los 53720 ms y el nodo oficial de destino empezó a transmitir a los 53760 ms ([#104](https://github.com/xejarque/ZephtaCore/issues/104)). El primer despliegue de la web falló porque GitHub no encontró el artefacto recién subido; se repitió y fue bien.

Las imágenes publicadas no se han grabado en ninguna placa: se probaron las candidatas indicadas. Pendientes: #97, #140, #141, #142.
