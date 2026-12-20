# Estado del plan de validación de releases

Seguimiento del plan propuesto sobre master 607fec3b (1.19.1-ztc.1). Última actualización: 2026-12-20.
Cómo ejecutar cada caso: [MESHBENCH.md](MESHBENCH.md). **Nada de lo de aquí se ha probado en placas.**

## Fases

| Fase | Estado | Hecho | Falta |
|---|---|---|---|
| 7. Estabilizar MeshBench | Casi | Veredicto por caso (#61), reloj de R2 y evidencia por caso (#64), misma radio en firmware y motor (#74), desborde del RTC (#76), cambio de repetidor en BBS sin reconstruir el motor (#77), entrada `repeats` para los 10 arranques (R3) | R3 ejecutado (ver abajo). Faltan los rojos de `interop`, `relayed_interop`, `diamond`, `route_recovery`, `mixed_chain` y el soak de master en Ubuntu |
| 8. Todas las pruebas en CI | A medias | Jobs de BBS, BBS Lite y ESP32-S3 (#68) y de Meshtastic oficial | Una pasada completa en verde sobre `dev`; job propio para `diamond_known` (llega con #73 y no cabe en el job de relay); límite de `bbs_sync_window_32` (necesita unos 5300 s y tiene 3000) y del job de BBS |
| 9. Meshtastic oficial | A medias | Texto en ambos sentidos, directo y a través del repetidor (#71) | Canal por defecto (el CC310 emulado no lo descifra), DM PKI, formatos, datos y enrutado |
| 10. Cobertura MeshCore | Sin empezar | Solo los casos que ya había en `test_relay.py` | Filas MeshCore y Companion de la matriz |
| 11. Convivencia de protocolos | Sin empezar | | Fila «Doble protocolo» |
| 12. Comparación entre releases | Sin empezar | Imágenes de referencia fijadas por SHA-256 (#62) | Métricas por mensaje y dirección (R6) |
| 13. Persistencia y actualización | Sin empezar | Casos previos `persistence` y MCUboot | Migración, cortes de energía, flash llena, BLE DFU |
| 14. Redes grandes | Sin empezar | | R8, 20 o más nodos |
| 15. Pruebas largas | Sin empezar | El RTC corregido permite pasar de 512 s | 8, 24 y 72 h, programación nocturna |
| 16. Banco de hardware | Sin empezar | Hay tres placas; se dejan para el final | NADD y repetidores ocultos en aire, canal Meshtastic por defecto, consumo |
| 17. Criterios de calidad | Sin empezar | | Qué es obligatorio para publicar (R4/R5) |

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

Arreglo en local en #79 (`6da6f168`, sin subir): `bbs::sync::Pull::restart()` en `BbsSync.h` pone a cero el estado de
paginación/fragmentos y reinicia desde `Summary`; `bbsSyncRequest()` lo llama para cualquier `op` activa hacia el par
que envía `Discover`. Test de host `ZTC-BBS-SYNC-012` (`703/703 passed`) y `bbs_sync_reset_rejoin` local en verde
(`2535,17 s`, UF2 `98ea0ea26e34e7acc97a8d9462a8191c1163f732baf19790f49cf70f5d443be6`, sin trazas). No probado en placas.

## Fallos del simulador, no del firmware

| Síntoma | Causa | Aviso |
|---|---|---|
| Nodo oficial MeshCore «sordo» hasta que transmite | virtual-sx1262 entrega una trama dentro de `SetRx` | [virtual-sx1262#14](https://github.com/MeshBench/virtual-sx1262/issues/14) |
| Los nodos se cuelgan a los 512 s | El RTC de Renode no tenía OVRFLW; corregido en `tests/meshbench` | [renode-infrastructure#266](https://github.com/renode/renode-infrastructure/pull/266) |
| Tiempos de aire y timeouts de TX falsos | El motor usa el preset del proyecto, no la modulación del chip | [meshbench#830](https://github.com/MeshBench/meshbench/issues/830) |
| Canal Meshtastic por defecto sin descifrar | El modelo de CC310 no ejecuta SaSi | [meshbench#831](https://github.com/MeshBench/meshbench/issues/831) |
| El companion oficial MeshCore 1.19.0 contesta un texto entre 1 y 7 s después de recibirlo | Sin determinar. Ocurre igual entre dos companions oficiales (2,7 s por mensaje en local), y no es el guardado de contactos (igual tras 25 s de silencio). Rompe `interop` y `relayed_interop`; no medido en placas | Sin avisar |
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
