# Alternativas de simulación y pruebas para placas LoRa en ZephtaCore

En el ecosistema LoRa/Zephyr no existe una única herramienta que simule a la vez CPU, radio SX1262, Wi-Fi, PSRAM, bootloaders propietarios y propagación RF multinodo. Este documento resume las opciones disponibles, qué valida cada una y sus límites reales frente a la matriz de hardware de [BBS_STORAGE_VALIDATION.md](BBS_STORAGE_VALIDATION.md).

---

## 1. MeshBench (Renode + QEMU)

Herramienta integrada en el repositorio ([MESHBENCH.md](MESHBENCH.md), [MESHBENCH_ROADMAP.md](MESHBENCH_ROADMAP.md)).

- **Qué emula:**
  - **nRF52840 (`rak4631` UF2):** ejecución en Renode con modelo virtual del SX1262 (`virtual-sx1262`) y motor RF compartido entre varios nodos (incluyendo interoperabilidad con firmware oficial MeshCore).
  - **ESP32 / ESP32-S3:** integra `qemu-system-xtensa` con modelo `sx1262`, pensado inicialmente para binarios con tabla de particiones ESP-IDF en `0x8000`.
- **Qué valida bien:** regresiones de protocolo multinodo, descubrimiento, mensajería cifrada, ACK, colisiones half-duplex y administración remota en `rak4631`.
- **Límites conocidos:**
  - `firmware.import` rechaza las imágenes `--sysbuild` de Zephyr para ESP32-S3 porque MCUboot va en `0x00000` y no existe tabla de particiones ESP-IDF en `0x8000`.
  - No cubre QSPI externa de ThinkNode M1 ni los bootloaders desplegados en ProMicro.

---

## 2. QEMU directo (`qemu-system-xtensa`)

Uso directo del binario `qemu-system-xtensa` incluido con MeshBench (o builds de Espressif) montando una imagen flash raw completa sin pasar por `firmware.import`.

- **Qué valida bien:**
  - Arranque real de **MCUboot** en ESP32-S3 (`OVERWRITE_ONLY_FAST` sobre flash de 16 MiB).
  - Actualización `slot1 -> slot0` y verificación byte a byte de aislamiento de particiones (`bbs_data`, `NVS`, `LittleFS`).
- **Límites reales comprobados en Heltec V4.3:**
  - No emula Quad PSRAM (`E (quad_psram)`), calibración Wi-Fi PHY (`PHY: error: pll_cal exceeds 2ms!!!`) ni `usb_serial_jtag` interactivo (stub sin consola).
  - Sin dispositivo `sx1262` conectado al bus SPI en la máquina QEMU por defecto, la aplicación Zephyr no alcanza el prompt interactivo.
  - Pasar `-m 2M` altera el mapa de RAM de la máquina `esp32s3` y rompe la verificación de `slot0` en MCUboot (`Image in the primary slot is not valid!`).

---

## 3. Wokwi (`wokwi-cli` / extensión de VS Code)

La alternativa de software más completa para probar **un único nodo ESP32-S3** (como Heltec V4.3) de extremo a extremo.

- **Qué emula:**
  - **ESP32-S3 nativo** con tamaño de flash configurable (4/8/16 MiB) y **PSRAM Quad u Octal** (`diagram.json`: `flashSize`, `psramSize`, `psramType`).
  - **Wi-Fi real** puenteado a la red local / pasarela virtual, lo que permite probar **Wi-Fi HTTP OTA** real sin placa física.
  - **MCUboot y mapas de particiones** mediante `wokwi.toml` (imagen fusionada o `flasher_args.json`).
  - **Consola `usb-serial-jtag`** funcional sin adaptadores externos.
  - **Radio SX1262 vía Custom Chips API:** Wokwi no incluye un SX1262 de serie, pero permite cargar un chip personalizado en C compilado a WebAssembly (`sx1262.chip.c` / `sx1262.chip.json`) para responder a transacciones SPI (`NSS`, `BUSY`, `DIO1`, `RESET`) y permitir que el firmware arranque hasta la CLI.
- **CI:** `wokwi-cli` permite ejecución headless (`--expect-text`, timeouts, captura serie).
- **Límites:**
  - Orientado a **1 nodo** (no sustituye la simulación RF multinodo).
  - Soporte de nRF52840 muy limitado frente a ESP32-S3.
  - `wokwi-cli` requiere `WOKWI_CLI_TOKEN` (plan Community gratuito para proyectos públicos; planes Hobby/Pro de pago para proyectos privados o uso intensivo en CI).

---

## 4. Renode standalone (fuera de MeshBench)

Uso directo de Renode con scripts `.resc` propios y periféricos en C#/Python para nRF52840.

- **Qué aporta sobre MeshBench:**
  - Modelado de **flash QSPI / SPI NOR** para probar `/ext/bbs` de ThinkNode M1 sin hardware.
  - Inyección controlada de **corrupción de sectores**, errores de lectura/escritura o pérdida de energía sobre el almacenamiento.
  - Ejecución de binarios reales de `promicro_sx1262` / `rak4631` con `bbs_lite.conf`.
- **Límites:**
  - El soporte de ESP32-S3 en Renode es mucho menos maduro que el de ARM Cortex-M / nRF52840.
  - No reproduce ni certifica los bootloaders propietarios reales desplegados en campo (Adafruit DFU single-bank/dual-bank, GDFU, SoftDevice v6/v7).

---

## 5. Zephyr `native_sim` (+ BabbleSim)

Especificación de diseño en [NATIVE_SIM_VIRTUAL_RADIO.md](NATIVE_SIM_VIRTUAL_RADIO.md). Compila el firmware Zephyr (kernel, colas de trabajo, LittleFS real, NVS, `CommonCLI`, `RepeaterBbs`) como ejecutable nativo POSIX en Linux.

- **Qué valida bien:**
  - Pruebas rápidas con **GDB, ASan y UBSan** sobre la pila real de Zephyr (no solo mocks unitarios de C++).
  - Corrupción real de **LittleFS** sobre un fichero de flash simulada en disco, agotamiento de espacio, compactación, `mc.bbs.repair` y `mc.bbs.reset`.
  - Simulaciones de corte de alimentación truncando o restaurando snapshots del fichero de flash.
- **Radio y multinodo (`BabbleSim`):**
  - `native_sim` requiere un shim de driver SPI/GPIO virtual para el SX1262 (`libvirtualsx1262`).
  - **BabbleSim** ofrece simulación determinista de medio físico compartido más rápida que el tiempo real, pero trae PHY de BLE e IEEE 802.15.4 de serie; para LoRa requiere escribir el puente PHY correspondiente.
- **Límites:** no ejecuta bootloaders (MCUboot/SoftDevice), offsets reales de silicio ni periféricos de hardware (PSRAM, Wi-Fi, SPI físico).

---

## 6. Simuladores de red y protocolo (`ns-3`, `Meshtasticator`, `Cooja`)

- **`ns-3` (módulos LoRa/LoRaMesh):** útil para estudiar colisiones, efecto captura, *duty cycle*, *Spreading Factor* y escalado a cientos de nodos.
- **`Meshtasticator`:** simulador específico de Meshtastic basado en su binario nativo Linux (`Portduino`) y modelo discreto de propagación.
- **`Cooja`:** simulador ligado al ecosistema Contiki-NG.
- **Límites:** ninguno ejecuta binarios ZephtaCore ni sirve para validar particiones, OTA, MCUboot o almacenamiento BBS.

---

## 7. Banco Hardware-in-the-Loop (HIL) automatizado

Guía y andamiaje inicial en [HIL_BENCH.md](HIL_BENCH.md) y `tests/meshbench/test_hil.py`. Combina placas físicas conectadas por USB con pruebas automatizadas mediante `twister` + `pytest`.

- **Aislamiento RF:** atenuadores SMA en línea (>= 30 dB por enlace / >= 60 dB de pérdida total) o cajas apantalladas, junto con parámetros `tempradio` fuera de la malla pública.
- **Automatización de fallos eléctricos:** uso de hubs USB con corte por puerto o relés programables (p. ej. Yepkit YKUSH o relés GPIO) para provocar cortes de alimentación deterministas durante publicación, compactación, `repair`, `reset` o transferencia OTA.
- **Qué valida que ningún emulador cubre:**
  - Bootloaders reales de **ProMicro** (Adafruit DFU single-bank/dual-bank, GDFU, SoftDevice v6/v7 y retorno a imágenes `> 0xa8000`).
  - Doble ciclo **Wi-Fi HTTP OTA** real y PSRAM/Wi-Fi PHY en **Heltec V4.3**.
  - Flash **QSPI física** de **ThinkNode M1** (conservación de datos ajenos a `/ext/bbs` y fallos reales de montaje).
  - Tiempos reales de borrado/escritura de flash y consumo eléctrico en reposo.

---

## 8. Tabla comparativa y recomendación práctica

| Herramienta | Binario real | Multinodo RF | Flash / Particiones | Wi-Fi + PSRAM (V4.3) | Bootloaders reales | Mejor uso en ZephtaCore |
|---|:---:|:---:|:---:|:---:|:---:|---|
| **MeshBench** *(integrado)* | Sí (nRF / ESP-IDF) | Sí (SX1262) | Parcial (nRF sí; Zephyr ESP32 no en `import`) | No | No (en ESP32 Zephyr) | Regresión multinodo `rak4631` e interop MeshCore |
| **QEMU directo** *(probado)* | Sí (ESP32-S3) | No | Sí (16 MiB byte-exacto) | No | Sí (MCUboot) | Verificar `OVERWRITE_ONLY_FAST` y aislamiento de particiones |
| **Wokwi** | Sí (ESP32-S3) | No | Sí | **Sí** | Sí (MCUboot) | Probar **Heltec V4.3 CLI + BBS + Wi-Fi OTA** sin placa |
| **Renode directo** | Sí (nRF52840) | Sí | Sí (incluida QSPI modelada) | No | Parcial | Probar **ThinkNode M1 QSPI** y corrupción controlada |
| **Zephyr `native_sim`** | Compilado POSIX | Solo con shim | Flash simulada (LittleFS/NVS real) | No | No | Tests rápidos de **BBS + LittleFS + CLI** con ASan/GDB |
| **HIL (`twister` + placas)** | Sí | Sí (real) | Sí (real) | Sí | **Sí (todos)** | Certificar **ProMicro DFU, V4.3 OTA doble y cortes de luz** |

### Recomendación por objetivo

1. **Heltec V4.3 (CLI interactiva + BBS interna + Wi-Fi HTTP OTA sin placa):** usar **Wokwi** con un custom chip mínimo `sx1262.chip.c`.
2. **ThinkNode M1 (QSPI) y ProMicro (`bbs_lite.conf`) antes de laboratorio:** ampliar **Renode** con dispositivo QSPI en `.resc` o completar `native_sim` según [NATIVE_SIM_VIRTUAL_RADIO.md](NATIVE_SIM_VIRTUAL_RADIO.md).
3. **Criterios P0 de release:** mantener los perfiles internos (`bbs_lite.conf`, `bbs_internal_*.conf`) como experimentales hasta superarlos en un banco **HIL físico**.
