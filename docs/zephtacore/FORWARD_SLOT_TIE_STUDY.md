# Empates de slot al reenviar: estudio de alternativas

Estado: estudio (2026-12-18), sin cambio de firmware. Contexto: [liquidraver/ZephCore#137](https://github.com/liquidraver/ZephCore/issues/137)
y el subir el suelo de la ventana LBT (rama aparte, `fix/lbt-forward-window-floor`). Simulación:
[forward_slot_mc.py](forward_slot_mc.py) (`python3 docs/zephtacore/forward_slot_mc.py 40000`, unos 65 s; semilla fija).

Marcas: **[C]** comprobado en código o por cálculo exacto; **[S]** simulado (Monte Carlo, modelo abajo); **[E]** estimado o sin medir.

## Resumen

| Pregunta | Respuesta |
|---|---|
| ¿Por qué empatan dos repetidores? | Los dos cuentan su espera desde el mismo fin de recepción y sortean un número entero de slots en la misma ventana (10 slots con poca contención). Con sorteos independientes empatan con probabilidad 1/W, sea cual sea la fuente aleatoria [C]. |
| ¿Ordenar por SNR lo arregla? | No. Con SNR iguales no cambia nada, y con SNR distintos sólo baja de 11 % a 9 % a cambio de más espera. A igual latencia, una ventana aleatoria más ancha empata menos [S]. Sirve para decidir **quién** sale primero, no para evitar el empate. |
| ¿Y mezclar un hash del nodo y del paquete? | Por sí solo no: es otro sorteo independiente y empata igual, 1/W [C]. Sólo ayuda si cada nodo puede **calcular el sorteo del vecino**, que es la propuesta de abajo. |
| ¿Retardo continuo como MeshCore upstream? | Peor por ms de espera: a igual ventana, el continuo casi dobla los empates (18,5 % frente a 11,5 %) [S]. Upstream empata poco (2,8 %) porque espera ~7 veces más (675 ms de media a SF8/62,5) [S]. |
| ¿Cancelar al oír la copia del vecino? | No resuelve el empate: los dos empiezan a la vez y ninguno oye al otro antes de transmitir. Además lo descartan ADR 0019 ("an echo still never cancels") y LLD 02 §19 [C]. |
| Mejor opción encontrada | **Sorteo determinista con vecinos conocidos** (abajo, "NADD"): 11,5 % → 1,7 % de pérdida en el diamante de dos repetidores, sin añadir espera, cuando los dos se tienen en la tabla de vecinos [S]. Con el suelo en 16 slots: 1,1 % (todos conocidos) y 4,1 % (la mitad) [S]. |
| Lo que ninguna opción arregla | Dos repetidores que **no se oyen** entre sí y un nodo común que oye a ambos: con la ventana de hoy las dos copias se solapan siempre (100 %), upstream pierde un 64 % [S]. Sólo lo arregla una ventana mucho mayor que el tiempo en el aire, o la captura. |

## 1. Mecanismo de hoy [C]

- `Mesh::computeForwardDelay()` (`zephcore/src/Mesh.cpp`): una tirada de `getCADFailRetryDelay()` menos el tiempo
  desde el fin de la recepción (`msSinceRxEnd()`), al menos 1 ms. Todos los repetidores que oyeron el paquete cuentan
  desde el mismo instante.
- `lbtBackoffDelayMs()` (`include/mesh/LbtBackoff.h`): `slot * (1 + rnd % W)`, con `W = lbtBackoffSlots(est)` =
  `2·est + 2` acotado a [10, 64]; 10 hasta que el estimador de contención se calienta y mientras está bajo.
- Slot = `LoRaRadio::getLbtSlotMs()`: CAD de 4 símbolos (`lbtCadSymbolsFor`) + 3 ms (`LBT_TURNAROUND_US`), redondeado
  hacia arriba. Preámbulo 32 símbolos con SF ≤ 8, 16 con SF ≥ 9 (`preambleLengthForSF`).
- Un CAD sólo ve una transmisión que ya empezó. Dos nodos en el mismo slot empiezan el CAD a la vez, lo ven libre y
  transmiten a la vez; en slots distintos el segundo ve al primero y espera al fin de esa recepción para volver a
  sortear (`checkSend()`, `wait_rx_end`).
- Los reintentos tras un canal ocupado usan el mismo sorteo con el TRNG (`sys_csrand_get()`).

Tiempos reales (BW 62,5 kHz, CR 4/5, flood de 116 bytes) [C]:

| SF | Tsym ms | slot LBT ms | tiempo en el aire ms | ventana W=10 ms | upstream 0..5t ms |
|---|---|---|---|---|---|
| 7 | 2,05 | 12 | 439 | 120 | 1097 |
| 8 | 4,10 | 20 | 796 | 200 | 1989 |
| 9 | 8,19 | 36 | 1296 | 360 | 3241 |
| 10 | 16,38 | 69 | 2920 | 690 | 7301 |
| 11 | 32,77 | 135 | 5186 | 1350 | 12964 |

## 2. Modelo de la simulación

- t = 0 es el fin de la recepción en todos los repetidores. Cada uno empieza su CAD en `max(sorteo, retraso + 1) + U(0, 1)`
  ms. El retraso de procesado sigue lo medido en LLD 02 §20 (build h: mediana 4 ms, p90 6, p99 99, máx. 136): 90 % en
  2-6 ms, 9 % en 6-40, 1 % en 40-136 [E: distribución ajustada a esos cuatro valores].
- Vulnerabilidad: un CAD no ve una transmisión que empieza después de que él empiece (V = CAD + 3 ms). Es lo que supone el
  diseño del slot [C], pero cuánto preámbulo necesita el CAD del SX126x para detectar no está medido [E]; la tabla de la
  §4.3 lo varía.
- Los repetidores se oyen entre sí (salvo en el caso "ocultos") y Bob oye a todos. Bob pierde el flood si ninguna copia le
  llega sola. Sin captura, salvo en la fila que lo dice (una copia ≥ 6 dB más fuerte se decodifica; potencias con
  dispersión N(0, 6 dB)) [E].
- El SNR medido lleva ruido de 0,75 dB y se cuantiza a 0,25 dB, como `snr_x4` [E].
- Upstream MeshCore: espera uniforme en [0, 5·t], t = 0,5 × tiempo en el aire, sin CAD; se para si `isReceiving()` ve un
  preámbulo, que se supone detectado a los 6 símbolos (+ 3 ms + 1 ms de bucle) [E]; reintento `nextInt(1,4) × 120` ms.
- 40 000 pruebas por celda; las diferencias de menos de ~0,4 puntos son ruido.

## 3. Por qué casi nada baja de 1/W [C]

- Dos sorteos independientes y uniformes en W slots coinciden con probabilidad 1/W. Da igual de dónde salga el número
  (TRNG, hash de la clave propia y del paquete): si el vecino no puede predecirlo, es otro sorteo independiente.
- Un retardo continuo en la misma ventana T = W·slot choca cuando los inicios quedan a menos de V: 2V/T − (V/T)² ≈ 2/W.
  Es el ALOHA puro frente al ranurado: partir el slot en trozos más finos que V empeora.
- Una franja por SNR (desplazamiento fijo según el SNR más el sorteo de siempre) empata con probabilidad
  E[(W − |Δdesplazamiento|)⁺] / W². Con SNR iguales es 1/W. Con SNR distintos baja, pero el desplazamiento añade espera,
  y gastada en ensanchar la ventana aleatoria esa espera baja más los empates.
- Una distribución que decrece en lugar de uniforme (rampa) es la que minimiza Σp² a igual espera media: gana ~1,5 puntos
  [S], no compensa.
- Lo único que rompe el 1/W es que los nodos **no** sorteen de forma independiente: que cada uno sepa qué sacará el otro.

## 4. Resultados

### 4.1 SF8/62,5, repetidores que se oyen entre sí [S]

Dos repetidores con el mismo SNR (el caso de MeshBench `diamond`):

| Esquema | Bob pierde el flood | 1.ª TX media (p50) ms |
|---|---|---|
| Hoy, W = 10 | 11,5 % | 98 (80) |
| W = 16 | 7,4 % | 136 (120) |
| W = 20 | 5,7 % | 163 (140) |
| Continuo en 10 slots | 18,5 % | 107 (99) |
| Rampa, misma media que W = 10 | 9,9 % | 93 (80) |
| Franja SNR, débil primero + W = 10 | 11,0 % | 255 (240) |
| Franja SNR, fuerte primero + W = 10 | 11,2 % | 119 (119) |
| Ventana Meshtastic 2^cw(SNR) | 0,9 % | 843 (740) |
| Upstream MeshCore 0..5t + `isReceiving()` | 2,8 % | 675 (593) |
| NADD, W = 10, se conocen | 1,7 % | 94 (80) |
| NADD, W = 10, se conocen la mitad de las veces | 6,8 % | 95 (80) |
| NADD, W = 10, se conocen + 7 vecinos que no oyeron el paquete | 1,7 % | 94 (80) |
| NADD, W = 16, se conocen | 1,1 % | 133 (120) |
| NADD, W = 16, la mitad | 4,1 % | 135 (120) |

Otros casos (pérdida / 1.ª TX media):

| Esquema | 2, SNR a 6 dB | 2, ambos fuertes (+12, +15 dB) | 3, SNR iguales | 3, SNR −6/0/+6 |
|---|---|---|---|---|
| Hoy, W = 10 | 11,1 % / 97 | 11,3 % / 97 | 1,1 % / 81 | 1,1 % / 81 |
| W = 16 | 7,3 % / 137 | 7,2 % / 137 | 0,4 % / 110 | 0,4 % / 110 |
| Franja SNR, débil primero | 9,1 % / 252 | 11,6 % / 297 | 1,0 % / 239 | 0,7 % / 192 |
| Franja SNR, fuerte primero | 9,3 % / 116 | 11,5 % / 97 | 1,1 % / 103 | 0,7 % / 129 |
| Meshtastic 2^cw(SNR) | 0,9 % / 566 | 0,4 % / 1744 | 0,0 % / 633 | 0,0 % / 276 |
| Upstream 0..5t | 3,0 % / 670 | 3,1 % / 674 | 0,1 % / 508 | 0,1 % / 508 |
| NADD W = 10, se conocen | 1,7 % / 94 | 1,7 % / 93 | 0,0 % / 76 | 0,0 % / 75 |

- Con **tres** repetidores que se oyen, el empate inicial es más frecuente (17 % hoy) pero Bob casi nunca pierde: el
  tercero ve el canal ocupado, espera y sale solo. El caso peligroso es el de **dos** caminos, el de #137.
- Con SNR altos el SNR deja de distinguir: Meshtastic satura en +10 dB (`SNR_MAX`, `RadioInterface::getCWsize`) y
  la franja "débil primero" da a los dos la misma franja.
- La ventana de Meshtastic empata poco porque espera mucho (0,6-1,7 s a SF8/62,5 con nuestro slot).

Coste de cada tasa de empate subiendo sólo la ventana (2 repetidores, SNR iguales) [S]:

| W | 10 | 16 | 20 | 32 | 40 | 64 |
|---|---|---|---|---|---|---|
| Bob pierde | 11,0 % | 7,4 % | 5,9 % | 3,5 % | 2,8 % | 1,9 % |
| 1.ª TX media ms | 97 | 137 | 164 | 243 | 297 | 457 |

Upstream (2,8 % a 675 ms) queda por debajo de esa curva: W = 40 da lo mismo en 297 ms. NADD con W = 10 (1,7 % a 94 ms)
queda muy por encima.

### 4.2 Con captura en Bob [S]

Si una copia ≥ 6 dB más fuerte se decodifica: hoy 5,7 %, W = 16 3,8 %, W = 20 3,1 %, NADD W = 10 0,9 %, NADD W = 16 con la
mitad conocida 2,1 %. Con dos repetidores a distancias parecidas de Bob la captura no ayuda.

### 4.3 De dónde sale lo que queda [S]

| Modelo, SF8, 2 repetidores | Hoy, W = 10 | NADD W = 10, se conocen |
|---|---|---|
| V = CAD + 3 ms; el slot sólo lleva el redondeo | 11,5 % | 1,9 % |
| Igual, slot + 2 ms de guarda | 9,9 % | 0,2 % |
| V = media CAD + 3 ms | 9,9 % | 0,1 % |
| Analítico, sin retraso ni fluctuación | 10,0 % | 0 % |

El margen entre slots contiguos es sólo el redondeo a ms: 0,8 ms en SF7, 0,6 en SF8, **0,2 en SF9**, 0,5 en SF10, 0,9 en
SF11 [C]. Con ~1 ms de diferencia entre los relojes de dos nodos (marcas de fin de recepción en ms enteros, despertar del
hilo) slots contiguos también chocan en el modelo; por eso SF9 sale peor que el resto (15 % hoy). Depende de cuánto
preámbulo necesite el CAD, que no está medido [E]. No se propone cambiarlo sin una medida en hardware.

### 4.4 Por SF, 2 repetidores, SNR iguales (pérdida / 1.ª TX media ms) [S]

| SF | Hoy W = 10 | W = 16 | W = 20 | NADD W = 10, se conocen | NADD W = 16, la mitad | Upstream 0..5t |
|---|---|---|---|---|---|---|
| 7 | 10,5 % / 58 | 6,7 % / 82 | 5,2 % / 99 | 0,9 % / 56 | 3,5 % / 81 | 2,9 % / 375 |
| 8 | 11,4 % / 97 | 7,2 % / 137 | 5,7 % / 164 | 1,9 % / 94 | 4,0 % / 135 | 2,7 % / 677 |
| 9 | 15,4 % / 174 | 9,6 % / 248 | 7,8 % / 294 | 5,9 % / 168 | 6,5 % / 243 | 3,2 % / 1090 |
| 10 | 12,5 % / 334 | 7,7 % / 469 | 6,4 % / 565 | 3,0 % / 319 | 4,7 % / 466 | 2,6 % / 2451 |
| 11 | 9,8 % / 655 | 5,8 % / 926 | 4,8 % / 1095 | 0,1 % / 629 | 3,2 % / 914 | 3,1 % / 4360 |

### 4.5 Repetidores que no se oyen [S]

Copias que se solapan en Bob (no hay CAD que valga): W = 10 y W = 20 **100 %** en SF7-SF11, W = 64 81-89 %, ventana
Meshtastic 48-56 %, upstream 64 %. La ventana de ZephCore es más corta que un paquete, así que dos repetidores ocultos
entre sí transmiten siempre solapados. Ninguna variante de slot lo cambia; sólo la captura (una copia ≥ 6 dB más fuerte) o
una ventana de varios tiempos en el aire, que es lo que upstream paga en latencia. Queda como límite conocido (§6).

## 5. Candidatas, ordenadas

| # | Opción | Empate, 2 repetidores SF8 | Espera añadida | Compatibilidad | Complejidad | Upstream |
|---|---|---|---|---|---|---|
| 1 | **NADD + suelo 16** | 1,1 % (se conocen), 4,1 % (la mitad), 7,4 % (no se conocen) | +40 ms media (por el suelo) | Sólo tiempos; ni un byte en el aire cambia | Media: una función pura, un gancho, ~1 KB | Nadie lo hace; proponible a ZephCore |
| 2 | Suelo de la ventana a 16-20 (otra rama) | 7,4 % / 5,7 % | +40 / +65 ms | Sólo tiempos | Mínima | ZephCore tiene 10 |
| 3 | Rampa en vez de uniforme | 9,9 % | −5 ms | Sólo tiempos | Baja | — |
| 4 | Franja por SNR (cualquier sentido) | 11,0-11,2 % iguales, 9,1-9,3 % a 6 dB | +20 a +200 ms | Sólo tiempos | Baja | Meshtastic: débil primero; MeshCore `calcRxDelay` (apagado por defecto): fuerte primero |
| 5 | Retardo continuo + `isReceiving()` (upstream) | 2,8 % | +580 ms | Sólo tiempos | Baja | MeshCore |
| 6 | Ventana 2^cw por SNR (Meshtastic) | 0,4-0,9 % | +470 a +1650 ms | Sólo tiempos | Baja | Meshtastic |
| — | Hash propio mezclado en el sorteo | 1/W, igual que hoy | 0 | — | — | — |
| — | Fluctuación por debajo del slot | 18,5 % | +10 ms | — | — | — |
| — | Cancelar al oír la copia | No aplica al empate | — | — | — | Descartado por ADR 0019 |
| — | Slot según el preámbulo | Sin efecto en el empate: el preámbulo ya limita el CAD y decide la captura | — | — | — | — |
| — | Ventana según la contención | Ya existe (`2·est + 2`); el problema es su suelo, que cubre el punto 2 | — | — | — | ZephCore |

Notas:

- **4, SNR.** El orden "débil primero" de Meshtastic tiene sentido para la cobertura (sale antes quien está más lejos del
  emisor), pero eso es otra pregunta y en MeshCore no está medida. Para los empates no compensa. Corrección a #137: la
  propuesta 2 dice que `calcRxDelay` de upstream ponía las copias débiles primero; es al revés. En
  `examples/simple_repeater/MyMesh.cpp` (MeshCore `companion-v1.17.1-2-g0679dbef`, líneas 542-544) el retardo es
  `(rx_delay_base^(0,85 − score) − 1) × airtime`: a más puntuación (más SNR), menos espera. Y está apagado por defecto
  (`rx_delay_base = 0.0f // turn off by default, was 10.0`, línea 891). Retrasa el procesado, no la transmisión [C].
- **5, upstream.** `getRetransmitDelay() = nextInt(0, 5·t + 1)`, t = tiempo en el aire × `tx_delay_factor` (mismo
  fichero, líneas 547-550), y `Dispatcher::checkSend()` espera si `isReceiving()` [C]. Empata poco por esperar mucho;
  a igual espera, el ranurado empata la mitad.
- **6, Meshtastic** (`meshtastic-firmware` `v2.8.1.8e6a88d-24-g82ea9b3e7`, `src/mesh/RadioInterface.cpp`
  `getTxDelayMsecWeighted`, `getCWsize`): cliente `2·CWmax·slot + rand(2^cw)·slot`, cw de 3 a 8 según SNR de −20 a
  +10 dB; router `rand(2·cw)·slot` [C]. Las tramas Meshtastic que reenviamos ya usan esa ventana (ADR 0019, `mt::windowSlots`);
  esto es sólo para floods MeshCore.

## 6. Propuesta: sorteo determinista con vecinos conocidos (NADD)

### Idea

Cada repetidor saca su slot de un hash de **su clave pública y del hash del paquete**. Ese número lo puede calcular
cualquiera que tenga su clave. Si el repetidor A tiene a B en su tabla de vecinos (y B a A), los dos calculan el slot de
ambos y deshacen el empate de la misma forma: el de mayor rango (otro hash de clave y paquete) se queda su slot y el otro
pasa al siguiente de su propia secuencia. Nadie se comunica; los dos llegan al mismo reparto porque parten de los mismos
datos.

- Con los vecinos que no conoce, el sorteo sigue siendo uniforme e independiente: nunca peor que hoy [S, filas "la mitad"].
- El hash del paquete (`Packet::calculatePacketHash`) no incluye la ruta, así que es el mismo en todos los repetidores [C].
- El rango cambia con cada paquete: nadie sale siempre primero.
- Los reintentos tras canal ocupado siguen con el TRNG (`getCADFailRetryDelay()` sin tocar).

### Regla exacta ("probe")

Para un paquete con hash `h` y ventana `W` (la de `lbtWindowSlots()`, ≤ 64):

1. Vista = yo + hasta `W − 1` vecinos de la tabla (los de mejor SNR; el SNR del enlace es casi recíproco, así A y B
   eligen casi los mismos).
2. Para cada nodo j de la vista: `seed_j = H(clave_j ‖ h)`; rango = 32 bits de `seed_j`; secuencia de slots
   `s_j(k) = H(seed_j ‖ k) mod W`, k = 0, 1, …
3. En orden de rango descendente, cada nodo toma el primer slot de su secuencia que no esté tomado (mapa de 64 bits).
4. Mi slot es el que me toca; el retardo es `slot_ms × (1 + slot)` menos el retraso de procesado, como hoy.

Una versión más simple ("lite": subir un slot mientras un vecino de mayor rango sacó ese mismo slot) **falla** con muchos
vecinos en la vista: dos nodos que suben a la vez acaban en el mismo hueco (16 % de pérdida con 20 vecinos, peor que hoy)
[S]. Y el reparto voraz sin tope de vista (cada vecino conocido ocupa un slot) empuja la espera: +80 ms con 20 vecinos
[S]. Por eso la vista se limita a `W − 1` vecinos y se reparte en orden de rango.

### Riesgos

- **La tabla de vecinos.** `RepeaterMesh::putNeighbour()` sólo la llena con adverts de repetidor oídos a 0 saltos o
  con respuestas a `discover` (`RepeaterMesh.cpp` 1148 y 1393) [C]. ZephCore no envía adverts zero-hop por defecto
  (`advert_interval = 0`) y el flood es cada 47 h (`NodePrefs.h`) [C]. Tras arrancar, dos repetidores pueden tardar en
  conocerse; en régimen estable se conocen tras el primer flood advert de cada uno, si se oyeron [E]. Con la mitad de
  pares conocidos la ganancia baja a la mitad (§4.1).
- **Ventanas distintas.** Si A y B tienen `est` distinto y por tanto W distinto, A predice mal el slot de B y el par vuelve
  al sorteo independiente. Con poca contención los dos están en el suelo y coinciden.
- **Sólo repetidores ZephCore con esto.** Un repetidor MeshCore oficial o un ZephCore sin el cambio no se puede predecir;
  con ellos todo sigue como hoy.
- **Predecibilidad.** Cualquiera con la clave de un repetidor sabe en qué slot reenviará un paquete. No abre nada que no
  abra ya transmitir encima a ciegas.
- **El margen de 0,2-0,9 ms entre slots** (§4.3) se queda: es el residuo de NADD en el modelo. Medirlo antes de tocarlo.

### Esbozo de implementación (no hecho)

- `zephcore/include/mesh/ForwardSlot.h` (nuevo, fichero del fork, sin Zephyr, como `LbtBackoff.h`):
  `uint32_t forwardSlotIndex(const uint8_t* self_key, const uint8_t* const* view, int n, const uint8_t* pkt_hash, uint32_t window)`.
  Hash: SHA-256 (`mesh::Utils::sha256`, ya en el camino de paquetes) o FNV-1a de 32 bits como
  `ContentionTracker::computePacketHash32`; mapa de slots en un `uint64_t` (W ≤ `LBT_BACKOFF_SLOTS_MAX` = 64); orden por
  inserción sobre ≤ 63 entradas. Sin heap.
- `Mesh::computeForwardDelay()` pasa a recibir el paquete (`computeForwardDelay(const Packet*)`; llamadores:
  `RepeaterMesh`, `RoomServerMesh`, `SensorMesh`, `CompanionMesh` y `Mesh::originFloodDelay`). Para un flood con
  vista no vacía: slot de `forwardSlotIndex()`; si no, `getCADFailRetryDelay()` como hoy. Los directos siguen igual:
  los reenvía un solo nodo. `Mesh.cpp` es fichero de upstream: cambio cercado `// ZTC:` y anotado en el inventario de
  costuras de `UPSTREAM_SYNC.md`.
- Gancho `virtual int Mesh::forwardSlotView(const uint8_t** keys, int max)` (por defecto 0). `RepeaterMesh` lo
  implementa con `neighbours[]` (entradas con `heard_timestamp != 0`, por SNR). El resto de roles no cambia. El
  `ForwarderSide` (dos radios) tampoco: allí nadie oyó la llegada del paquete.
- Tests de host `tests/unit/ztc_forward_slot_tests.cpp`:
  - `ZTC-FWDSLOT-001`: dos nodos con el otro en su vista nunca sacan el mismo slot (10 000 hashes de paquete, W 10, 16, 64).
  - `-002`: el resultado está en [0, W) cuando la vista cabe, no depende del orden de la vista y es determinista.
  - `-003`: sin vista, el slot reparte por igual los W valores (cuenta por valor dentro de una tolerancia fija).
  - `-004`: tres nodos con vistas cruzadas incompletas (A conoce a B, B no a A) no empatan más que 1/W.
  - En `dispatcher_tests`/`foreign_relay_tests`: un reintento tras LBT ocupado sigue usando `getCADFailRetryDelay()`;
    un directo no usa la vista.
- MeshBench (`tests/meshbench/test_relay.py`):
  - `diamond_known`: como `diamond`, pero Relay y Relay2 mandan `advert.zerohop` y se comprueba que cada uno tiene al
    otro en `neighbors` antes de que Alice inunde; varias rondas. Al ser determinista, cada ronda debe cumplir que las dos
    primeras TX distan ≥ un slot (20 ms a SF8/62,5) y que Bob recibe; no hace falta estadística. Cada lanzamiento de
    Renode debe quedar por debajo de ~500 s simulados (el `RTC1` de 24 bits del nRF52840 desborda a los ~536 s,
    `.agents/skills/meshbench/SKILL.md` §2): con ~35 s por ronda, unas 10 rondas por lanzamiento y repetir lanzamientos.
    Un UF2 inmutable y un `ZTC_LAB` propio por ejecución; comparar el SHA-256 de `results/<caso>/images.json` con el
    fichero probado (misma skill, §5).
  - `diamond` sin cambios como control: con el sorteo independiente se espera ~1 empate cada 10 rondas.
  - Opcional, `diamond_hidden` (Relay–Relay2 a 200 dB) para dejar escrito el límite de §4.5; hoy fallaría siempre.
- Documentación: ztc ADR nuevo (decisión de tiempos, no de bytes), cláusula en `docs/ARCHITECTURE.md`, línea en
  `docs/zephtacore/CAD.md`; RAM y flash medidos en rak4631 repetidor. Candidato a la lista de PRs para upstream.
- Prueba en el aire: dos repetidores que se oyen y un tercero que sólo los oye a ellos, `lbt.stats` y las líneas
  `rxend` en ambos; contar floods perdidos en el tercero con `dev` y con el cambio.

## 7. Recomendación

1. **Subir ya el suelo a 16** (la otra rama): 11,5 % → 7,4 % por +40 ms, sin riesgo. 20 da 5,7 % por +65 ms; a partir de ahí
   cada punto cuesta mucha espera (tabla de la §4.1).
2. **NADD encima**, como cambio aparte con ADR: con vecinos conocidos baja a ~1 % sin más espera. Antes de escribirlo,
   decidir cómo se conocen los repetidores (hoy depende del flood advert de 47 h).
3. **No** ordenar por SNR para evitar empates, ni retardo continuo, ni fluctuación dentro del slot, ni cancelar.
4. Dejar documentado el caso de repetidores ocultos entre sí (§4.5): es real (dos cerros que no se ven y un valle común) y
   la ventana actual no lo cubre en absoluto. Decidir si se acepta como límite o si merece su propio estudio.

## Preguntas abiertas

- ¿Cuánto preámbulo necesita el CAD de 4 símbolos para detectar? Decide si los slots contiguos chocan (§4.3), sobre todo
  en SF9.
- ¿Con qué frecuencia dos repetidores vecinos se tienen en la tabla en la red real? Mirar `neighbors` en los repetidores
  del tejado.
- ¿Se envían adverts zero-hop al arrancar? Si no, NADD tarda hasta 47 h en servir tras un reinicio.
