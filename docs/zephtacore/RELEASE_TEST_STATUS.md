# Estado del plan de validación de releases

Seguimiento del plan propuesto sobre master 607fec3b (1.19.1-ztc.1). Última actualización: 2026-12-19.
Cómo ejecutar cada caso: [MESHBENCH.md](MESHBENCH.md). **Nada de lo de aquí se ha probado en placas.**

## Fases

| Fase | Estado | Hecho | Falta |
|---|---|---|---|
| 7. Estabilizar MeshBench | Casi | Veredicto por caso (#61), reloj de R2 y evidencia por caso (#64), misma radio en firmware y motor (#74), desborde del RTC (#76), cambio de repetidor en BBS sin reconstruir el motor (#77), entrada `repeats` para los 10 arranques (R3) | Ejecutar R3 y anotar la dispersión; cerrar los rojos de `candidate` e `interop`; fallo de `bbs_lite_rotation` solo en CI; soak de master en Ubuntu |
| 8. Todas las pruebas en CI | A medias | Jobs de BBS, BBS Lite y ESP32-S3 (#68) y de Meshtastic oficial | Una pasada completa en verde sobre `dev`; job propio para `diamond_known` (llega con #73 y no cabe en los 45 min de relay); límite de `bbs_sync_window_32` (necesita unos 5300 s y tiene 3000) |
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

## Fallos del simulador, no del firmware

| Síntoma | Causa | Aviso |
|---|---|---|
| Nodo oficial MeshCore «sordo» hasta que transmite | virtual-sx1262 entrega una trama dentro de `SetRx` | [virtual-sx1262#14](https://github.com/MeshBench/virtual-sx1262/issues/14) |
| Los nodos se cuelgan a los 512 s | El RTC de Renode no tenía OVRFLW; corregido en `tests/meshbench` | [renode-infrastructure#266](https://github.com/renode/renode-infrastructure/pull/266) |
| Tiempos de aire y timeouts de TX falsos | El motor usa el preset del proyecto, no la modulación del chip | [meshbench#830](https://github.com/MeshBench/meshbench/issues/830) |
| Canal Meshtastic por defecto sin descifrar | El modelo de CC310 no ejecuta SaSi | [meshbench#831](https://github.com/MeshBench/meshbench/issues/831) |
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
