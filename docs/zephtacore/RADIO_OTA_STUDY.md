# Actualización de firmware por radio en repetidores nRF52 — estudio de viabilidad

Estado: estudio (2026-12-17). Decisión propuesta en [ztc ADR 0043](../adr/ztc/0043-radio-firmware-update.md).
Ámbito: repetidores ProMicro (nRF52840 + SX1262: E22-900M30S, E22-900M22S, HT-RA62; y la variante LR2021) y,
por extensión, todos los nRF52840 con bootloader Adafruit. Caso de uso: **punto a punto**, el operador se acerca a
1-2 km de un repetidor concreto y le envía la imagen.

Marcas: **[C]** comprobado (código, hoja de datos, norma, compilación); **[E]** estimado o sin medir.

## Resumen

| Pregunta | Respuesta |
|---|---|
| ¿Es legal? | Sí. Lo mejor es **869,4-869,65 MHz a ≤500 mW PRA y 10 %** (360 s/h) [C]. Para velocidad, 868,0-868,6 MHz a 25 mW y 1 % [C]. |
| ¿Modo de radio? | **GFSK 50 kb/s** en 869,475 MHz: ≈75 s por imagen completa, cabe en el 10 % y no pisa el canal de la malla (869,587-869,649) [E]. Modo rápido opcional: GFSK 250 kb/s en 868,3 MHz, ≈18 s [E]. |
| ¿La radio lo soporta? | SX1262 sí: el driver GFSK de Zephyr ya está en el árbol, apagado; activarlo cuesta **+936 B de flash y 0 B de RAM** [C]. LR2021/LR11xx: hace falta escribir el modo FSK en nuestro driver [C]. |
| ¿Dónde se guarda la imagen? | Hoy no hay sitio seguro: imagen repetidor 339 KiB y companion 461 KiB en una partición de 680 KiB [C]. |
| ¿Quién la activa? | **El bootloader Adafruit no puede**: no copia nada al arrancar y, si la app queda inválida, solo se recupera por USB [C]. La vía a prueba de cortes es **MCUboot en 0x26000 con un *firmware loader* por radio** (ver §4). Exige una migración por USB, una sola vez. |
| ¿Hace falta mandar todo? | No. Un **parche *in-place*** de `detools` entre releases seguidas ocupa **≈32 KB frente a 346 KB** [C], ≈6 s de aire en GFSK 50k. La imagen completa queda como alternativa (§3.1). |
| ¿Quién envía? | Prueba de concepto: **companion por USB + script Python**. Producto: **flasher web (Web Serial)**. Después, BLE desde el móvil. |

## 1. Marco legal (UE y España)

Fuentes [C]: ERC/REC 70-03 Anexo 1 (ed. octubre 2025, igual en junio 2026, docdb 4863/4980); Decisión 2006/771/CE
consolidada con (UE) 2025/105; EN 300 220-2 V3.3.1 (2025-03) y EN 300 220-1 V3.1.1 §5.21; CNAF Orden TDF/732/2026
(BOE-A-2026-15661), notas UN-39, UN-111, UN-118 y UN-135.

| Sub-banda (MHz) | PRA | Ciclo | Ancho | Notas |
|---|---|---|---|---|
| 863-865 | 25 mW | 0,1 % o polite | toda la banda | Audio y radioenlaces fijos en España (UN-111, UN-118) |
| 865-868 | 25 mW | 1 % o polite | toda la banda | **RFID de 2 W en 865,6-867,6 en España** (UN-135), más amplio que en la UE |
| 868,0-868,6 | 25 mW | 1 % o polite | 600 kHz | LoRaWAN (868,1/868,3/868,5) |
| 868,7-869,2 | 25 mW | 0,1 % o polite | 500 kHz | |
| **869,4-869,65** | **500 mW** | **10 %** o polite | 250 kHz | Aquí vive la malla MeshCore UE (869,618, BW62,5) |
| 869,7-870 | 5 mW / 25 mW | libre / 1 % | 300 kHz | |

- El ciclo cuenta **por dispositivo, por sub-banda y por hora** (definición de Ton/Tobs/Fobs de la 2006/771/CE) [C].
  Los ACK cuentan una vez. Los presupuestos de sub-bandas distintas se suman [E].
- En 869,4-869,65 el 10 % del repetidor **se comparte con su tráfico de malla**, que también emite en esa sub-banda.
- Acceso «polite» (EN 300 220-1 §5.21) [C]: Ton ≤ 1 s (4 s en diálogo), Toff ≥ 100 ms, ≤ 100 s/h por 200 kHz, CCA ≥ 160 µs.
  Para una transferencia masiva el 10 % de 869,4-869,65 es más generoso.
- España no añade restricciones a los SRD no específicos de 863-870 MHz respecto a la Decisión de la CE, salvo el plan
  RFID de UN-135 [C].

## 2. Capa física

Hojas de datos [C]: SX1261/2 Rev 2.2, LR2021 Rev 2.1, Ebyte E22-900M30S v1.5. Tiempos para 419 840 B en paquetes de
255 B con un ACK cada 16 [E]:

| Modo | Sensibilidad | Emisión | Tiempo real | Cabe en | Alcance a ras de suelo, 20 dB margen [E] |
|---|---|---|---|---|---|
| **GFSK 50k, 500 mW, 869,475** | ≈ −108 dBm [E] | 70 s | 75 s | 10 % | ≈ 1,4 km (≈ 4,6 km sin margen) |
| GFSK 250k, 25 mW, 868,3 | −104 dBm [C] | 14 s | 18 s | 1 % | ≈ 0,5 km |
| LoRa SF7/BW250, 500 mW, 869,525 | −121 dBm [C] | 329 s | 336 s | 10 % (justo) | > 5 km, pero ocupa el canal de la malla |
| LR2021 FSK 50k, 500 mW | −116 dBm [C] | 70 s | 75 s | 10 % | ≈ 3 km |
| LoRa SF8/BW62,5 (malla, por referencia) | ≈ −129 dBm | 3645 s | 61 min | no cabe | — |

- GFSK 50 kb/s con Fdev 25 kHz ocupa ≈100 kHz: centrado en 869,475 MHz va de 869,425 a 869,525 y deja libre el canal
  de la malla (869,587-869,649) [E].
- Driver SX126x (`sx126x_gfsk.c`, `lora_config_gfsk()`) [C]: 600 b/s-300 kb/s, Fdev + BR/2 ≤ 250 kHz, CRC CCITT de
  2 bytes, carga ≤ 255 B. `lora_config()` y `lora_config_gfsk()` se excluyen; cambiar de modo exige parar la
  recepción (`-EBUSY` si no). Mientras está en GFSK el nodo no oye la malla. CAD y RX duty cycle solo existen en LoRa.
- Pendiente de comprobar: si los registros de sync, CRC y whitening de GFSK sobreviven al warm-start; ZephCore solo
  retiene 0x08AC y 0x0889 (AGENTS regla 10).
- Compilación `promicro_sx1262` con `-DCONFIG_LORA_GFSK=y` [C]: repetidor 346 940 → 347 876 B (+936 B), companion
  471 632 → 472 552 B (+920 B); RAM sin cambios (108 708 B y 232 424 B, este al 88,7 %).
- LR2021 tiene FSK hasta 2 Mb/s y FLRC en sub-GHz (≥ 307 kHz, no cabe en 869,4-869,65), pero nuestro driver solo
  compila LoRa; LR11xx tampoco tiene GFSK [C].

**Potencia.** 25 mW PRA son ≤ 14 dBm conducidos con antena de 2 dBi; 500 mW PRA, ≤ 27 dBm [C]. Con el
E22-900M30S las dos fuentes discrepan (ganancia del PA de 7 dB según una medida a 907 MHz, de 10-11 dB según la tabla
de Ebyte, que parece copiada del modelo de 433 MHz) [C]. Para 500 mW PRA: entre +14 y +20 dBm en el SX1262; para
25 mW: entre +2 y +7 dBm. La placa no sabe si lleva PA: el modo OTA necesita una potencia configurada explícitamente
y acotada por sub-banda.

**Hallazgo aparte.** `zephcore/boards/nrf52840/promicro_sx1262/board.conf` dice «10 dBm in, ~30 dBm at the antenna»
para el E22-900M30S; ninguna fuente lo respalda (10 dBm dan ≈17-21 dBm). No afecta a la OTA; se apunta en el backlog.

## 3. Almacenamiento

Mapa SD v6 actual (`zephcore/boards/common/nrf52_partitions_sdv6.dtsi`): SoftDevice 0-0x26000, app 0x26000-0xD0000
(680 KiB), NVS 16 KiB, /lfs 128 KiB, bootloader 0xF4000.

Tamaños medidos [C] (`zephyr.bin`, `promicro_sx1262`, variante zephtacore):

| Imagen | Bruta | gzip -9 | xz | lz4hc | Delta 1.18.3-ztc.1 → 1.19.0-ztc.1 (zstd --patch-from) |
|---|---|---|---|---|---|
| Repetidor | 346 348 B | 241 979 | 213 884 | 277 193 | **33 713 B** |
| Companion | 470 204 B | 330 459 | 291 408 | 377 418 | 51 780 B |

- Repetidor: queda un hueco de ≈349 KB tras la app; una copia sin comprimir cabe hoy con ≈2,4 KB de margen,
  es decir, deja de caber en cuanto crezca. Comprimida (≈242 KB) cabe con holgura, pero choca con la reserva BBS Lite
  (160 KiB, ztc ADR 0036).
- Companion: solo cabe un delta. El companion ya se actualiza por BLE DFU desde el móvil; queda fuera de alcance.
- Un delta normal necesita la imagen vieja intacta mientras se reconstruye la nueva; en la ProMicro solo cabe el
  parche *in-place* de §3.1.

### 3.1. Actualización incremental

Parches `detools` 0.x (PyPI) entre los binarios publicados de 1.18.3-ztc.1 y 1.19.0-ztc.1 [C]:

| Lo que se envía | Repetidor | Companion | Aire en GFSK 50k [E] |
|---|---|---|---|
| Imagen completa | 346 348 B | 470 204 B | ≈ 75 s (repetidor) |
| Parche secuencial, heatshrink | 30 758 B | 50 963 B | ≈ 6 s |
| Parche secuencial, lzma | 21 519 B | 35 711 B | ≈ 4 s |
| **Parche *in-place*, heatshrink** (segmentos de 4 KiB) | **31 889 B** | 52 644 B | **≈ 6 s** |

- El parche secuencial lee la imagen vieja y escribe la nueva en otro sitio: necesita dos ranuras. El *in-place*
  transforma la imagen sobre su propia región, segmento a segmento; es el que encaja en la ranura única del loader.
- `detools` en C (BSD-2) reanuda tras un corte: `detools_apply_patch_in_place_init()` recibe las funciones
  `step_set`/`step_get` para guardar y recuperar el paso [C] (`c/detools.h`). El paso se guarda en flash, junto a la
  sesión del loader.
- No está en el manifiesto de west: sería un módulo nuevo o una copia en el árbol (AGENTS regla 5). Falta medir cuánto
  ocupa en el loader el aplicador *in-place* con heatshrink.
- Con 10 veces menos datos caben modos lentos de largo alcance: LoRa SF7/BW250 a 500 mW, ≈25 s; incluso los ajustes
  de la malla (SF8/BW62,5, CR 4/8) darían ≈280 s de emisión, dentro del 10 % horario, a un salto y sin cambiar de modo,
  pero con el canal de la malla ocupado todo ese tiempo [E].
- Condiciones:
  - El emisor necesita el binario exacto que lleva el repetidor. Con releases basta guardar los binarios publicados;
    las compilaciones del builder web son únicas y habría que conservarlas, o mandar la imagen completa.
  - El parche es pequeño mientras el código no se desplace mucho. Entre versiones lejanas, o si cambia el orden del
    enlazado, crece; siempre se puede caer a la imagen completa.
  - Sin el loader (opción A de §4) el parche acorta la transferencia, pero no la ventana de riesgo de la copia.

## 4. Activación: el punto crítico

Código de Adafruit_nRF52_Bootloader leído en las etiquetas 0.6.0, 0.9.2, 0.10.0, 0.11.0 y master 1371d2f [C]:

- Se compila en **banco único** (`DUALBANK_FW` apagado). Aun con doble banco, la copia del banco 1 solo ocurre dentro
  de la sesión DFU; al arrancar solo se reanudan actualizaciones de SoftDevice o bootloader (`bootloader.c:478-531`).
  Escribir `bank_1 = VALID_APP` en los settings (0xFF000) no hace nada.
- Una app instalada por UF2 deja los settings con `crc=0`: el bootloader solo mira que el vector de 0x26000 no sea
  0xFFFFFFFF (`msc_uf2.c:202-241`).
- Si la app queda borrada o inválida, el nodo entra en **DFU por USB**, nunca en BLE OTA, salvo GPREGRET 0xA8
  (`main.c:289-343`). Un repetidor en un tejado queda inservible hasta que alguien suba.
- Desde la 0.11.0 una ACL impide a la app escribir el MBR y 0xF4000-0x100000 hasta el siguiente reset.
- El MBR (S140 6.1.1) solo persiste COPY_BL y VECTOR_TABLE_BASE_SET; COPY_SD copia flash a flash pero no se reanuda.
- Versión desplegada en las SuperMini/nice!nano: probablemente 0.6.0 [E]; se lee en `NRF_TIMER2->CC[0]` o en
  `INFO_UF2.TXT`.

| Opción | Riesgo ante corte de luz | Recuperación | Migración |
|---|---|---|---|
| A. La app copia del staging a 0x26000 (RAM o COPY_SD) | Ventana ≈13 s por actualización [E] | Solo USB | Ninguna |
| B. Que el bootloader copie el banco 1 | No funciona | — | — |
| C. MCUboot *overwrite-only* en 0x26000 | Ninguno: MCUboot reanuda | Radio | Una vez, por USB |
| **D. MCUboot + *firmware loader* por radio en 0x26000** | **Ninguno**: si la app queda a medias, arranca el loader | **Radio** | **Una vez, por USB** |
| E. Sustituir el bootloader Adafruit (COPY_BL) | Bajo en la copia; un bootloader malo solo se arregla por SWD | Radio | Remota posible, pero arriesgada |

- **C no cabe**: con MCUboot (≈24-32 KiB [E]) quedan ≈324 KiB por ranura, menos que el repetidor (339 KiB). MCUboot
  upstream tiene el gancho de descompresión (`BOOT_DECOMPRESSION`), pero nada en nuestro árbol aporta el compresor.
- **D cabe**: MCUboot ≈32 KiB + loader ≈64-96 KiB [E] deja ≈550 KiB para la app, más que el companion. MCUboot y
  sysbuild ya lo soportan (`BOOT_FIRMWARE_LOADER`, `share/sysbuild/images/firmware_loader`).
- El loader es una imagen Zephyr mínima de la misma placa: SPI + driver SX126x en GFSK + flash + SHA-256, sin BLE ni
  malla. La app, tras la sesión autenticada, deja los parámetros de la sesión y el hash esperado y fuerza el modo
  loader (`BOOT_FIRMWARE_LOADER_BOOT_MODE`). El loader borra y escribe la ranura de la app a medida que recibe.
  Mientras no haya escrito nada, vuelve a la app al vencer el tiempo; desde que empieza a borrar, se queda en el loader
  y se anuncia hasta terminar. MCUboot comprueba el hash antes de arrancar la app.
- los dos registros GPREGRET del nRF52840 ya están ocupados: el índice 0 por Adafruit y el 1 por ZephCore (`ZephyrBoard.cpp`): el modo de arranque irá en RAM retenida.
- La migración a D es un UF2 con MCUboot + loader + app que no toca NVS ni /lfs (0xD0000 en adelante). Lleva el vector
  de MCUboot en 0x26000 y `crc=0`, así que el bootloader Adafruit lo arranca. UF2 y BLE DFU de Adafruit siguen
  disponibles como último recurso.
- La opción A es la única sin migración. Vale para nodos accesibles; para repetidores de montaña no.

## 5. Protocolo punto a punto (esbozo)

1. En LoRa, por la malla: login de administrador al repetidor, que informa del **SHA-256 de su imagen actual**, y
   orden remota (nombre en el espacio `z.`, ztc ADR 0014/0026). La orden lleva modo, frecuencia, potencia, tipo de
   carga (imagen completa o parche desde ese SHA-256), tamaño, versión destino y **SHA-256 de la imagen resultante**.
2. El repetidor comprueba placa y versión, guarda la sesión y reinicia en el loader. El emisor cambia a GFSK.
3. Bloques de ≤ 240 B con número de secuencia y CRC del paquete; ACK con mapa de bits cada 16 paquetes; reenvío
   selectivo. Contabilidad del ciclo de trabajo en los dos extremos.
4. Con parche, el loader lo guarda en flash, comprueba la imagen de origen y lo aplica *in-place* guardando el paso;
   tras un corte sigue desde ese paso. Si algo falla, pide la imagen completa.
   El loader solo acepta una imagen cuyo SHA-256 coincida con el recibido en la sesión autenticada. Inyectar paquetes
   en GFSK puede abortar la transferencia, pero no instalar otra imagen.
5. Fin: MCUboot valida y arranca la app; el emisor vuelve a LoRa y comprueba la versión por la malla.

Sin heap en la ruta de paquetes; en la app, todo en el hilo principal.

## 6. Emisores

El companion no tiene sitio para 410 KiB: el host le pasa trozos al ritmo de la radio. Tramas companion de ≤ 176 B
(`companion_framing.h`), ≈168 B útiles; las respuestas por debajo de 0x80 no se pierden [C].

| Emisor | Transporte | Trabajo | Riesgo de compatibilidad | Esfuerzo |
|---|---|---|---|---|
| **Companion + PC, script Python** | USB CDC | Una orden propia del fork (inicio, trozo, estado, cancelar) con respuestas < 0x80; ~150 líneas de pyserial | Bajo si el host detecta el fork por `PACKET_DEVICE_INFO` | Bajo |
| **Flasher web** (`custom_builder_web/`) | Web Serial | Misma orden; ya tiene catálogo y SHA-256 (`flasher-core.js`) | Igual | Medio |
| nexus-android | BLE NUS | Su codec MeshCore es mínimo; el USB solo habla Meshtastic | Igual | Alto |
| zephbbs-app | 2.º servicio BLE (módem BBS) | Nueva orden de módem; exige `bbs_modem.conf` | Ninguno con MeshCore | Medio |
| Rol KISS modem + PC | USB CDC | Suborden SetHardware para GFSK | Toca el protocolo KISS de upstream | Bajo/medio |
| Otro repetidor | Radio | Reenvía su propia imagen | Riesgo de propagación como gusano | Alto |

- El BLE da ≈3,5-6 KB/s con una trama por evento; basta una ventana de 4-8 trozos para no frenar la radio
  (≈0,7-1,4 KB de RAM en el companion, que va al 88,7 %).
- La orden de trozo debe responder tras la transmisión o el ACK del repetidor, no al encolar como `CMD_SEND_RAW_DATA`.
- El companion puente sale de LoRa durante la transferencia (1-3 min).
- Las dos apps propias son zephbbs-app, por el módem BBS BLE (`CONFIG_ZEPHCORE_COMPANION_BBS_BLE`), y
  nexus-android, por BLE NUS. Ambas quedan para después del flasher web.

## 7. Coste y fases

| Fase | Contenido | Coste estimado |
|---|---|---|
| 1. PoC de enlace | GFSK entre dos ProMicro, sin escribir flash: tasa de error, alcance, tiempo real | +0,9 KB flash |
| 2. Loader + MCUboot | Layout nuevo, imagen loader, migración UF2, prueba de cortes de luz | MCUboot + loader ≈96-128 KiB de flash [E]; medir |
| 3. Sesión y emisor | Orden `z.` en el repetidor, orden del fork en el companion, script Python | Medir |
| 4. Incremental | Parche *in-place* `detools` en el loader; el emisor guarda los binarios publicados | Medir el aplicador |
| 5. Producto | Flasher web; BLE; LR2021 FSK | — |

## 8. Lo que falta medir

- Versión real del bootloader en las ProMicro desplegadas.
- Tamaño de MCUboot y de la imagen loader para `promicro_sx1262`.
- Que MCUboot encadenado tras Adafruit + SoftDevice arranca bien y que el loader usa SPI y el SX1262 sin la app.
- Retención de los registros GFSK en el warm-start.
- Potencia real del E22-900M30S a +2…+20 dBm con vatímetro.
- Alcance y tasa de error de GFSK 50 kb/s en el aire.
- Tamaño del aplicador *in-place* de `detools` con heatshrink y tiempo de aplicación en el nRF52840.
- Tamaño de los parches entre versiones más separadas y con compilaciones del builder web.
- Nada de esto se ha probado en hardware.
