# Repetidores ocultos entre sí: estudio de alternativas

Estado: estudio (2026-12-18), sin cambio de firmware. Continúa la §4.5 del
[estudio de empates de slot](https://github.com/xejarque/ZephtaCore/pull/67) (`FORWARD_SLOT_TIE_STUDY.md`, rama
`docs/forward-slot-tie-study`), que lo dejó como límite conocido. Contexto: [liquidraver/ZephCore#137](https://github.com/liquidraver/ZephCore/issues/137).
Simulación: [hidden_repeaters_mc.py](hidden_repeaters_mc.py) (`python3 docs/zephtacore/hidden_repeaters_mc.py 20000`,
unos 20 s, semilla fija). MeshBench: ejecución local descrita en la §5.

Marcas: **[C]** comprobado en código o por cálculo exacto; **[S]** simulado (Monte Carlo); **[M]** medido en MeshBench
(simulación de emuladores, no radio real); **[L]** dato de la literatura o de un fabricante; **[E]** estimado o sin medir.

Todas las cifras van primero para el **preset Portugal 868 (869,618 MHz, 62,5 kHz, SF7, CR 4/6)**, el que usa casi
toda la red en España, y después para SF8/62,5 y el resto.

## Resumen

| Pregunta | Respuesta |
|---|---|
| ¿Qué pasa? | Dos repetidores R1 y R2 oyen el mismo paquete de X, no se oyen entre sí y tienen un vecino común, Bob, que no oye a X. Los dos terminan de recibir a la vez y reenvían dentro de la ventana LBT (120 ms a SF7/62,5), mucho más corta que el paquete (508 ms). El CAD no ve al otro. En Bob las dos copias se solapan **siempre** [C, S, M]. |
| ¿Cuánto se pierde en Bob? | Sin diferencia de potencia, el 100 % (MeshBench: 0 de 10 recibidos a SF7/62,5 y 0 de 10 a SF8/62,5, §5) [S, M]. Con desvanecimiento normal y captura (copia ≥ 6 dB más fuerte que llegue **antes**) ~76 % [S]. |
| ¿La captura lo arregla? | Sólo a medias y sin control: el receptor se queda con la copia fuerte si llega primero; si la fuerte llega después, dentro del preámbulo de la débil, se pierden las dos [L]. Con desvanecimiento normal Bob pierde 3 de cada 4. |
| ¿Subir el suelo de la ventana (16-20) lo empeora? | No en el modelo de la literatura: 75,9 % (10), 75,8 % (16), 76,3 % (20) a SF7 [S]. La otra rama puede seguir. |
| ¿Upstream MeshCore y Meshtastic? | Upstream reparte 0..5t (0-1,3 s a SF7) y pierde 63 % sin captura y 48 % con ella. Meshtastic CLIENT 72 % / 55 %; ROUTER 100 % / 77 %, igual que nosotros: su ventana de router es también más corta que el paquete [S]. |
| ¿Cancelar al oír la copia? | No aplica: los ocultos no se oyen. Además ADR 0019 ("an echo still never cancels") y la preferencia documentada del mantenedor lo descartan [C]. |
| Mejor opción | **Aplazamiento de pares ocultos (HPD)**: un repetidor que sabe, por las rutas que oye, que otro repetidor que **no** oye recibe a la vez de X, compara un rango determinista (el mismo hash de NADD) y, si pierde, espera un paquete más la ventana. Pérdida 0 % cuando los dos lo saben, la mitad si sólo uno, sin tocar ni un byte en el aire [S]. Coste: ~630 ms más sólo en el repetidor que cede, sólo en esos pares. |

## 1. El caso y su mecanismo [C]

Topología (cuadrado sin diagonales):

```
          X
        /   \
      R1     R2      R1 y R2 no se oyen
        \   /
         Bob         Bob no oye a X
```

- Los dos repetidores cuentan su espera desde el mismo fin de recepción (`Mesh::computeForwardDelay()`, `zephcore/src/Mesh.cpp`)
  y sortean 1..W slots (`lbtBackoffDelayMs()`, `include/mesh/LbtBackoff.h`). El CAD de cada uno sólo puede ver
  transmisiones que oye; aquí no oye la del otro, así que ninguno cede.
- El hueco entre los dos inicios es como mucho W·slot; para que Bob decodifique hace falta un hueco mayor que el tiempo en el
  aire del paquete, o captura.

Tiempos (flood de 116 bytes) [C]:

| Preset | Tsym ms | slot LBT ms | ventana W = 10 ms | preámbulo ms | tiempo en el aire ms | upstream 0..5t ms |
|---|---|---|---|---|---|---|
| **Portugal 868, SF7/62,5 CR 4/6** | 2,05 | 12 | 120 | 74 | **508** | 1271 |
| EU/UK Narrow, SF8/62,5 CR 4/8 | 4,10 | 20 | 200 | 148 | 1164 | 2911 |
| MeshBench (tempradio), SF8/62,5 CR 4/5 | 4,10 | 20 | 200 | 148 | 796 | 1989 |
| SF10/250 CR 4/5 | 4,10 | 20 | 200 | 83 | 607 | 1518 |
| EU/UK Long Range, SF11/250 CR 4/5 | 8,19 | 36 | 360 | 166 | 1133 | 2831 |

En todos los presets la ventana es entre 3 y 6 veces más corta que el paquete. La pérdida no depende del SF.

## 2. Captura en el receptor [L]

| Hecho | Fuente |
|---|---|
| Rechazo cocanal LoRa del SX1261/2: 5 dB a SF7, 19 dB a SF12 (interferente CW, BW 125 kHz) | Semtech, datasheet SX1261/2 rev. 2.2, tabla de especificaciones del receptor (CCR_L) |
| Modelos de red: dos tramas del mismo SF se separan si la deseada es ≥ 6 dB más fuerte | Georgiou y Raza, "Low Power Wide Area Network Analysis: Can LoRa Scale?" (arXiv 1610.04793); Croce et al., IEEE Comm. Letters 2018 (arXiv 1803.06534) |
| El receptor se engancha a la primera trama tras unos 4 símbolos de preámbulo; una segunda trama que empieza antes de que termine la primera la hace fallar aunque sea más fuerte | Sørensen et al., arXiv 1902.02866 (SX1276) |
| Si la más fuerte llega durante el **preámbulo** de la débil se pierden las dos ("no recapture"); sólo hay re-captura si llega durante la **cabecera** física de la débil | Haxhibeqiri et al., "LoRa Scalability: A Simulation Model Based on Interference Measurements", Sensors 17(6):1193, 2017 (SX127x) |
| La fuerte que llega primero sobrevive si supera el umbral | Attia, Heusse, Duda, "Message in Message" (charla, IRIT 2021), modelo de referencia |

No hay medida publicada para SX126x con dos tramas LoRa reales; el modelo usa 6 dB y, como variantes, 3 dB y la
re-captura en la cabecera [E]. MeshBench aplica un modelo parecido: "locked on, then N of its 8 header symbols were
destroyed by a collision it could not capture over" y "receiver-busy" para la segunda [M].

Consecuencia: con copias de potencia parecida en Bob (los dos repetidores a distancias comparables) no hay captura, y
cuando la hay sólo ayuda si la fuerte sale primero, cosa que ningún repetidor sabe: ninguno conoce su potencia en Bob.

## 3. Alternativas estudiadas

### 3.1 Resultados, Portugal 868 (SF7/62,5, CR 4/6) [S]

Pérdida en Bob (%) por esquema y modelo de captura; 20 000 pruebas por celda. "Desvanecimiento": potencia de cada copia
N(0, 6 dB), umbral 6 dB, sin re-captura (modelo por defecto). Última columna: inicio medio de la primera y de la segunda
transmisión desde el fin de la recepción.

| Esquema | Sin captura | ΔP = 10 dB | Desvanecimiento | Umbral 3 dB | + re-captura en cabecera | 1.ª / 2.ª TX ms |
|---|---|---|---|---|---|---|
| ZephtaCore hoy, W = 10 | 100 | 50,4 | 75,9 | 63,3 | 74,6 | 58 / 98 |
| Suelo 16 | 100 | 50,3 | 75,8 | 64,0 | 74,7 | 82 / 145 |
| Suelo 20 | 100 | 49,8 | 76,3 | 64,0 | 74,6 | 98 / 177 |
| Upstream MeshCore 0..5t | 63,2 | 32,2 | 48,5 | 40,8 | 47,8 | 433 / 860 |
| Meshtastic CLIENT (2·CWmax + 2^cw por SNR) | 71,8 | 35,4 | 54,7 | 45,8 | 53,8 | 443 / 852 |
| Meshtastic ROUTER (rand(2·cw)) | 100 | 50,0 | 76,6 | 63,9 | 73,4 | 56 / 109 |
| Aleatorio entre 2 ventanas de un paquete | 50,0 | 24,4 | 37,3 | 32,1 | 37,0 | 232 / 577 |
| Aleatorio entre 4 ventanas de un paquete | 25,3 | 12,4 | 18,7 | 15,9 | 18,3 | 644 / 1467 |
| Enlace débil (SNR < mediana) cede un paquete | 49,6 | 25,0 | 38,4 | 32,1 | 36,7 | 231 / 579 |
| **HPD, los dos se conocen** | **0** | **0** | **0** | **0** | **0** | 79 / 730 |
| HPD, cada uno conoce al otro con p = 0,5 | 49,5 | 24,3 | 37,9 | 31,7 | 37,2 | 68 / 417 |
| HPD + suelo 16, se conocen | 0 | 0 | 0 | 0 | 0 | 113 / 838 |

### 3.2 Otros presets (pérdida sin captura / con desvanecimiento, 1.ª / 2.ª TX ms) [S]

| Esquema | EU/UK Narrow SF8/62,5 CR 4/8 | MeshBench SF8/62,5 CR 4/5 | SF10/250 | SF11/250 |
|---|---|---|---|---|
| Hoy, W = 10 | 100 / 76,1 — 98 / 163 | 100 / 76,5 — 98 / 163 | 100 / 75,8 — 97 / 163 | 100 / 76,4 — 175 / 294 |
| Upstream 0..5t | 63,9 / 48,3 — 979 / 1947 | 63,8 / 48,6 — 679 / 1343 | 64,2 / 48,6 — 517 / 1020 | 64,2 / 49,0 — 952 / 1893 |
| Meshtastic CLIENT | 87,8 / 66,5 — 620 / 1193 | 76,0 / 57,2 — 622 / 1197 | 66,1 / 50,1 — 621 / 1190 | 72,2 / 55,1 — 975 / 1885 |
| Aleatorio entre 4 ventanas | 25,1 / 19,1 — 1362 / 3128 | 24,8 / 18,9 — 1021 / 2339 | 24,7 / 18,9 — 854 / 1936 | 24,9 / 19,1 — 1589 / 3576 |
| **HPD, se conocen** | **0 / 0 — 131 / 1534** | **0 / 0 — 130 / 1164** | **0 / 0 — 130 / 976** | **0 / 0 — 234 / 1799** |
| HPD, p = 0,5 | 50,2 / 37,2 — 114 / 846 | 49,8 / 38,0 — 113 / 666 | 50,1 / 38,1 — 114 / 569 | 49,5 / 38,3 — 204 / 1053 |

Lo que se arregla en un preset se arregla en todos: la pérdida sólo depende de si el hueco supera un paquete, y el coste
de HPD escala con el tiempo en el aire (1,2-1,5 paquetes de espera para el que cede).

### 3.3 Lectura de cada opción

1. **Ventana mayor que el paquete, al azar** (upstream, Meshtastic CLIENT, "K ventanas"). Es ALOHA: la pérdida baja como
   1/K y la espera sube como K paquetes. Para un 10 % sin captura hacen falta ~10 ventanas: 5 s a SF7, 12 s a SF8 CR 4/8.
   Y la paga **cada** reenvío, también los que no tienen ningún oculto al lado. Descartada.
2. **Ordenar por SNR del enlace de llegada** ("el que oyó débil cede"). Sin datos comunes, el SNR de R1 y el de R2 desde X
   son independientes: con un umbral, la mitad de las veces caen en el mismo lado. Da lo mismo que tirar una moneda (50 %) y
   cuesta un paquete a la mitad de todos los reenvíos. Descartada.
3. **Captura por SNR en Bob**. Haría falta que salga primero el que llega más fuerte a Bob. Sólo es posible si Bob es un
   repetidor de la tabla de vecinos de los dos (SNR recíproco), y aun así sólo salva los casos con ≥ 6 dB de diferencia.
   Es un refinamiento posible del rango de HPD, no una opción por sí sola.
4. **Supresión por ruta / vecinos de vecinos (HPD)**. Ver §4. Es la única que llega a 0 sin cobrar a todos.
5. **Cancelar al oír la copia** (Meshtastic CLIENT). No aplica: los ocultos no se oyen. Y lo descartan ADR 0019 y el
   mantenedor (si el único nodo del que dependes cancela, pierdes el mensaje).
6. **Transmisión concurrente sincronizada** (Glossy, Chirpbox). Necesita copias idénticas y alineadas por debajo de medio
   símbolo [L: arXiv 2005.13816; Szafranski et al., FGSN 2022, que además miden batido por desviación de frecuencia en
   LoRa]. Los reenvíos MeshCore no son idénticos (cada uno añade su hash a la ruta) y el retraso de procesado varía
   milisegundos. Descartada.
7. **Subir el suelo de la ventana** (otra rama). Neutro aquí (§3.1): ni ayuda ni empeora en el modelo de la literatura. Si
   el SX126x re-capturase dentro del preámbulo (no está medido), una ventana más corta ayudaría algo; no es razón para frenar
   esa rama.
8. **Aceptarlo y documentarlo**, con una pauta de instalación: dos repetidores que cubren el mismo valle deberían verse; si
   no se ven, uno de los dos con `set repeat off` o con región distinta para ese tráfico. Es lo que hay hoy, sin coste,
   pero depende de que el operador lo sepa.

### 3.4 Qué hacen otros [C]

- **MeshCore upstream** (`examples/simple_repeater/MyMesh.cpp`, `companion-v1.17.1-2-g0679dbef`, líneas 542-553 y
  891-893): `getRetransmitDelay() = nextInt(0, 5·t + 1)`, t = tiempo en el aire × `tx_delay_factor` (0,5);
  `calcRxDelay` apagado (`rx_delay_base = 0`). No tiene nada específico para ocultos; su ventana larga es lo que le da
  el 63 %.
- **Meshtastic** (`meshtastic-firmware` `v2.8.1.8e6a88d-24-g82ea9b3e7`, `src/mesh/RadioInterface.cpp`
  `getTxDelayMsecWeighted` líneas 866-884, `computeSlotTimeMsec` 1427-1438; `src/mesh/FloodingRouter.cpp`
  `roleAllowsCancelingDupe` / `perhapsCancelDupe` 117-152): CLIENT espera 2·CWmax slots + rand(2^cw) slots, cw 3-8
  según SNR (débil primero); ROUTER rand(0, 2·cw) slots, la ventana corta; CLIENT cancela al oír la copia, ROUTER nunca,
  ROUTER_LATE pasa a la ventana tardía si oyó a otro. Su documentación ([mesh-algo](https://meshtastic.org/docs/overview/mesh-algo/),
  [demystifying ROUTER_LATE](https://meshtastic.org/blog/demystifying-router-late/)) tampoco trata los ocultos: dos ROUTER
  ocultos colisionan como los nuestros (100 % sin captura, tabla 3.1).

## 4. Propuesta: aplazamiento de pares ocultos (HPD)

### Idea

Un repetidor R1 que va a reenviar un flood que le llegó de X (último salto de la ruta) mira si conoce otro repetidor R2 que
también es vecino de X y que R1 **no** oye. Si existe, los dos recibieron el paquete a la vez y nada los separa. Los dos
calculan el mismo rango, `H(id ‖ hash del paquete)` (el de NADD), y el de menor rango espera, además de su sorteo de
siempre, **un tiempo en el aire más la ventana LBT más dos slots**. Así su copia empieza cuando la del otro ya terminó en
cualquier nodo que oiga a ambos. Nadie se comunica, nadie cancela, nada cambia en el aire.

### De dónde sale el conocimiento, sin bytes nuevos [C]

Cada flood que un repetidor recibe (también los duplicados) lleva la ruta: `path[n-1]` es quien lo transmitió (lo oímos
directamente) y `path[n-2]` es quien se lo pasó a él (su vecino). De ahí, con cada paquete:

- "Oigo directamente a `path[n-1]`" → tabla de directos.
- "`path[n-2]` es vecino de `path[n-1]`" → tabla de dos saltos, si `path[n-2]` no está en la de directos.

Los adverts flood de R2 reenviados por X dan lo mismo con la clave completa de R2. No depende de los adverts zero-hop que
llenan `neighbours[]` (apagados por defecto, `advert_interval = 0`), y en una red con tráfico se aprende en minutos [E].

### Regla exacta

Para un flood con último salto X que este repetidor va a reenviar:

1. Si no hay último salto (flood de origen, `path_len = 0`), sin cambios: no se sabe quién transmitió.
2. Candidatos = entradas (X, P) de la tabla de dos saltos con P no oído directamente y P distinto de mí.
3. Para cada candidato, rango_P = H(id_P ‖ h) y rango_yo = H(id_yo ‖ h), con id = el primer byte de hash de ruta (el único
   que llevan todas las rutas) y h = `Packet::calculatePacketHash` (no incluye la ruta, igual en todos).
4. Si algún candidato tiene rango mayor que el mío: retardo = sorteo de hoy + tiempo en el aire del paquete + W·slot + 2·slot.
   Si no, sorteo de hoy. Con rangos iguales (mismo primer byte) nadie cede: como hoy.

### Propiedades [S]

- Los dos se conocen: 0 % en todos los presets. Sólo uno: la mitad (cede o no según el rango). Ninguno: igual que hoy.
- Sólo cuesta latencia, y sólo al que cede de un par oculto: unos 630 ms a SF7/62,5 (730 frente a 98 ms de la segunda copia),
  ~1,0 s a SF8/62,5 CR 4/5, ~1,4 s a SF8 CR 4/8. Ni un byte más ni un TX más.
- Si R1 oye a R2 pero R2 no a R1 (enlace asimétrico), R1 lo tiene por directo y no cede; R2 cede si pierde el rango. Si no
  cede y sale primero, el CAD de R1 lo ve y R1 espera: también se separan.
- Falso positivo (no hay ningún Bob común): R2 llega ~1 paquete más tarde a su lado de la red. Upstream paga más que eso en
  cada salto (0..5t).
- Se suma con NADD (pares que sí se oyen, nivel de slot) y con el suelo 16: HPD + suelo 16 sigue en 0 %.

### Riesgos

- Hash de ruta de 1 byte: colisiones de identidad. Peor caso, un aplazamiento de más o de menos; nunca peor que hoy.
- Tablas que envejecen: entradas con marca de tiempo y caducidad (p. ej. la del flood advert, 47 h por defecto) [E].
- La ruta de un paquete puede venir de un repetidor que no aplica HPD (MeshCore oficial): no cambia nada para él; HPD sólo
  separa pares donde los dos lo tienen.
- No arregla los floods de origen (path vacío) que oyen dos repetidores ocultos; sería un cambio aparte con la identidad del
  emisor del advert (sólo adverts llevan clave).

### Esbozo de implementación (no hecho)

- `zephcore/include/mesh/HiddenPeers.h` (fichero del fork, sin Zephyr, como `LbtBackoff.h`): tabla fija de
  directos (prefijo, última vez) y de pares (X, P, última vez), p. ej. 32 + 32 entradas, ~400 B; `noteFloodPath(path,
  n, sz, now)` y `bool shouldYield(self_prefix, last_hop, pkt_hash)`. Sin heap, orden de inserción, reemplazo del más
  viejo. El rango comparte la función de NADD.
- Alimentación: `RepeaterMesh::logRx()` (`app/RepeaterMesh.cpp` 943), que el `Dispatcher` llama para cada paquete
  decodificado antes de deduplicar (`src/Dispatcher.cpp` 380). Cambio cercado `// ZTC:`.
- Decisión: `RepeaterMesh::getRetransmitDelay()` (`app/RepeaterMesh.cpp` 993) suma `getEstAirtimeFor(len) +
  lbtWindowSlots()·slot + 2·slot` cuando `shouldYield()`. `Mesh::computeForwardDelay()` no cambia: los reintentos tras
  canal ocupado siguen con el TRNG. Room server, sensor y companion, sin cambios en la primera versión.
- Tests de host `tests/unit/ztc_hidden_peers_tests.cpp`: `ZTC-HIDDEN-001` un par oculto conocido por ambos nunca
  devuelve "ceder" en los dos ni en ninguno (10 000 hashes); `-002` un par que se oye directamente nunca cede; `-003`
  path vacío nunca cede; `-004` caducidad y reemplazo; `-005` primer byte igual: nadie cede.
- ztc ADR nuevo (decisión de tiempos), cláusula en `docs/ARCHITECTURE.md`, línea en `docs/zephtacore/CAD.md`; RAM y
  flash en rak4631 repetidor; candidato a PR upstream.

## 5. MeshBench

### Ejecutado en local [M]

UF2 del repetidor RAK4631 de `dev` 998ae4e0 (fila `rak4631|repeater|zephtacore` del manifiesto), SHA-256
`465184df74def6dabd1369dd29c7ef7ec2ef2f14c5d1e8e6d6ad8a5b1c609209`; MeshBench 0.5.0 en macOS arm64, Alice = MeshCore
oficial 1.14.1. Script de ejecución propio (fuera del repo) con la topología de la §1: Alice → Relay y Relay2 (95 dB), Relay–Relay2
200 dB (no se oyen), los dos → Bob, Alice–Bob 200 dB. Preset del motor fijado con `radio.preset` y el mismo `tempradio` en
los cuatro nodos. 10 adverts de Alice por lanzamiento, un lanzamiento por fila. Otras simulaciones MeshBench de otras tareas
corrían a la vez en la misma máquina.

| Caso | Bob recibe | Detalle |
|---|---|---|
| **Portugal 868, ocultos, misma potencia** | **0 / 10** | Huecos entre las dos TX de 0 a 90 ms; tiempo en el aire 508 ms. Bob: una copia "collision", la otra "receiver-busy" |
| Portugal 868, ocultos, Relay2 10 dB más débil en Bob | 7 / 10 | Las 3 pérdidas son las rondas en que la débil salió primero; la fuerte, ocupada la recepción, se pierde ("interference") |
| EU/UK Narrow (SF8/62,5 CR 4/8), ocultos, misma potencia | 0 / 10 | Huecos de 0 a 210 ms; tiempo en el aire 1164 ms |
| EU/UK Narrow, ocultos, 10 dB | 4 / 10 | Igual: se pierde siempre que sale primero la débil |
| Portugal 868, control: Relay–Relay2 a 95 dB (diamante) | 4 / 10 | 6 rondas con las dos TX a 0-10 ms: el CAD no separó |
| Igual, paso del motor 5 ms | 4 / 7 | 3 empates (0-10 ms); en las 3 últimas rondas ningún relay transmitió, sin causa encontrada |

Lo de los ocultos coincide con la simulación y con la literatura: sin diferencia de potencia se pierden todas, y con ella sólo
se salva la fuerte cuando llega primero.

El control del diamante a SF7 **no** se da por bueno: 6 de 10 empates frente al ~10 % que da el Monte Carlo del estudio de
slots. Los eventos del motor van en pasos de 10 ms y el slot a SF7 es de 12 ms; además el retraso de procesado emulado
desplaza 30-40 ms todas las TX. No se ha separado qué parte es del motor, de la carga de la máquina o del firmware. Hay que
repetirlo en una máquina sin otras simulaciones y en hardware antes de sacar conclusiones para NADD a SF7.

### Caso propuesto para `tests/meshbench/test_relay.py`

`hidden`: cinco nodos, todos ZephtaCore salvo Alice. Hace falta un salto intermedio (Hub) para que el paquete llegue a
Relay y Relay2 con último salto conocido (regla 1).

| Enlace (pérdida dB) | Alice | Hub | Relay | Relay2 | Bob |
|---|---|---|---|---|---|
| Alice | — | 95 | 200 | 200 | 200 |
| Hub | 95 | — | 95 | 95 | 200 |
| Relay | 200 | 95 | — | **200** | 95 |
| Relay2 | 200 | 95 | **200** | — | 95 |
| Bob | 200 | 200 | 95 | 95 | — |

- Preset del motor con `wb.call("radio.preset", {"preset": "Portugal 868"})` y `tempradio 869.618,62.5,7,6,10` en
  los nodos, para que motor y firmware coincidan (ver la nota de abajo).
- Preparación: `advert` (flood) en Relay y en Relay2 y esperar a que Hub los reenvíe: cada uno aprende al otro como par
  oculto de Hub.
- 10 rondas de `advert` de Alice en un lanzamiento (< 500 s simulados, límite del RTC1). Hoy: Bob pierde las 10. Con HPD:
  en cada ronda las TX de Relay y Relay2 distan ≥ un tiempo en el aire y Bob recibe; al ser determinista no hace falta
  estadística.
- Control: el mismo caso con Relay–Relay2 a 95 dB (diamante a SF7), que no debe cambiar.

### Nota sobre los casos actuales [M]

El motor de MeshBench calcula el tiempo en el aire y las colisiones con **su** preset, no con el que deja `tempradio` en
el chip. `test_relay.py` no lo fija, así que corre con el de serie, EU/UK (Narrow) SF8/62,5 **CR 4/8**: los eventos dicen
"1164 ms on air" mientras el firmware está en CR 4/5 (796 ms). `node.radio` lo enseña ("assumed": SF8, CR 4/8). Los
casos pasan porque el motor entrega igual, pero los tiempos de las trazas no son los del firmware. Conviene fijar el preset
del motor en cada caso (`radio.preset`) igual que el `tempradio`; no se cambia aquí porque `test_relay.py` lo tocan
otras ramas.

## 6. ¿Es frecuente en España? [E]

- Hace falta un cuadrado sin diagonales: X ve a R1 y a R2, R1 y R2 no se ven, Bob ve a los dos y **no** ve a X. Si Bob oye
  a X ya tiene el paquete y la colisión no le importa.
- En sierra (repetidores en cumbres y collados, pueblos en el valle) los repetidores de cumbre casi siempre se ven entre sí:
  es el diamante con vecinos mutuos, el caso de NADD. El oculto aparece con un pico dominante X que ve dos laderas o dos
  valles separados por una loma; R1 y R2 en cada lado; Bob en una zona baja que ve las dos laderas pero no el pico (un
  fondo de valle encajado, una costa con un cabo en medio).
- En ciudad es más probable: repetidores en tejados que se tapan entre sí por edificios y que cubren la misma calle o el
  mismo barrio, con un repetidor alto (X) que los ve a los dos.
- Bob suele ser un companion o un repetidor de valle. Si es repetidor, la pérdida corta la rama entera que cuelga de él.
- Sin medida: las tablas de HPD dirían cuántos pares hay. Hoy se puede estimar con `neighbors` de los repetidores y las
  rutas de los floods recibidos (pares que aparecen como vecinos del mismo X y no entre sí).

## 7. Recomendación

1. **HPD** (§4) como cambio aparte con ztc ADR, después de NADD y compartiendo su rango. Es la única opción que llega a 0 sin
   cobrar a todos los reenvíos, no cambia bytes y no cancela.
2. Mientras tanto, **documentar la pauta de instalación** (§3.3, punto 8) en la guía de repetidores.
3. **No** alargar la ventana al azar (upstream, Meshtastic CLIENT, K ventanas), ni ordenar por SNR, ni cancelar.
4. **El suelo 16-20 de la otra rama no afecta** a este caso; puede seguir.
5. Añadir el caso `hidden` a MeshBench con el preset Portugal 868 cuando exista HPD, y fijar el preset del motor en los casos
   actuales.

## Preguntas abiertas

- ¿Re-captura el SX126x una trama más fuerte que llega durante el preámbulo de otra? Sólo hay medidas de SX127x. Una prueba
  de banco con dos nodos transmitiendo a la vez con 6-10 dB de diferencia lo diría.
- ¿Cuántos pares ocultos hay en la red real? Hace falta la tabla de dos saltos o recoger rutas de varios repetidores.
- ¿Ceder ~630 ms en un lado es aceptable para los usuarios a SF7, o se limita HPD a pares con un vecino común **conocido**
  (Bob repetidor visto en rutas), con menos falsos positivos y sin cubrir los companions?
