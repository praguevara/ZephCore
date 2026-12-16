# Entrega y estado de validación de almacenamiento BBS

Rama `codex/bbs-safe-storage` rebasada sobre `dev` (`f62a933d`, incluyendo MeshBench).
Referencia publicada `1.19.0-ztc.1` en `3ab96427`. Se han cerrado los hallazgos de revisión
R02–R12 y ejecutado las pruebas de host, empaquetado, compilación y simulación MeshBench;
la validación en placas físicas de laboratorio sigue pendiente.
Consultar [ztc ADR 0042](../adr/ztc/0042-bbs-safe-storage.md) para los límites físicos,
[BBS_SAFE_STORAGE_PLAN.md](BBS_SAFE_STORAGE_PLAN.md) para el plan inicial y
[SIMULATION_ALTERNATIVES.md](SIMULATION_ALTERNATIVES.md) para las alternativas de simulación y banco HIL.

## Orden de trabajo

1. Revisar la diferencia completa con dev y las reglas de AGENTS.md. Ejecutar en Linux
   `python3 tests/run.py run --sanitize`. Casos nuevos en `tests/unit/ztc_bbs_tests.cpp`
   con identificadores REGION-001, REPAIR-001, REPAIR-002 y ADMIN-001.
   Confirmar también los casos existentes de persistencia, rotación, pines, avisos,
   correo, sincronización y permisos. Los tests host del motor completo no compilan
   toda la integración Zephyr ni sustituyen las pruebas del perfil Lite.
2. En un árbol preparado, cargar `source "$HOME/zephyr-seed/env.sh"`.
   Usar compilaciones limpias por rol y verificar la salida de `bbs_layout.py`.
   El empaquetado llama automáticamente a ese script para nRF52 y ESP32 con sysbuild.
   Revisar especialmente la representación de reg en zephyr.dts, el DFU manifest y los
   símbolos de enlace en cada arquitectura. No relajar límites para hacer pasar un fallo.
3. Comparar Companion y repetidor convencionales de todas las placas afectadas con
   la release publicada y con dev. Añadir una placa ajena como control. Compilar
   la matriz completa de QSPI y los perfiles experimentales de CI.
4. Promover únicamente perfiles con compatibilidad demostrada. Hasta entonces mantener
   V4.3 y ProMicro de distribución en el mapa publicado sin BBS interna.
   Dejar el resultado en dev tras revisión del propietario. La publicación se decide aparte.

## Compilaciones de referencia

```sh
west build -b heltec_wifi_lora32_v43/esp32s3/procpu zephcore --pristine --sysbuild -- \
  -DEXTRA_CONF_FILE="boards/common/repeater.conf;boards/common/zephtacore.conf;boards/common/bbs_internal_16.conf"
python3 zephcore/scripts/bbs_layout.py esp32 --experimental

west build -b promicro_sx1262 zephcore --pristine -- \
  -DEXTRA_CONF_FILE="boards/common/repeater.conf;boards/common/zephtacore.conf;boards/common/bbs_lite.conf"
python3 zephcore/scripts/bbs_layout.py nrf --experimental

west build -b thinknode_m1 zephcore --pristine -- \
  -DEXTRA_CONF_FILE="boards/common/repeater.conf;boards/common/zephtacore.conf"
python3 zephcore/scripts/bbs_layout.py nrf
```

Repetir con ProMicro LR2021, RAK4631 (SD v6 en este árbol), T1000-E (SD v7),
Heltec V3 (8 MiB), XIAO S3 y C3/C6 (4 MiB) y el fragmento correspondiente.
Comprobar también V4.3 con feeds. Confirmar la inclusión de cada overlay en el DTS
final y la coincidencia entre la aplicación y MCUboot de los slots históricos.
Comprobar que el enlace de una imagen sobredimensionada falla.

## Antes de tocar placas

Usar unidades de laboratorio. Registrar el bootloader real y guardar los datos de
prueba. Apartar el ZIP antiguo de dev y cualquier imagen V4.3 con slot secundario
en 0x5d0000. Si se instaló ese MCUboot, restaurar por USB el conjunto compatible
con ambos slots históricos antes de volver a probar OTA. La geometría compilada
en la aplicación no identifica el bootloader instalado. No usar nodos de montaña.

## Criterios de aceptación

- P0 V4.3 con MCUboot publicado. Repetir dos actualizaciones OTA consecutivas,
  desde 1.19.0-ztc.1 hacia el firmware nuevo y desde éste a otro nuevo.
  Comprobar WiFi en repetidor y BLE en Companion donde corresponda.
  Inspeccionar sectores de cabecera, TLV, trailer y borrados de recuperación.
  Repetir con la reserva interna activa y llena, con cambio de rol, vuelta a la
  release compatible y nuevo arranque. Un update puede perder mensajes.
- P0 ProMicro SX1262. Identificar Adafruit single-bank, dual-bank o GDFU y el
  SoftDevice antes de cada prueba. Medir zonas temporales y borrados con UF2,
  web flasher, DFU BLE y GDFU según soporte real. Probar también el retorno a
  imágenes normales mayores que 0xa8000. Ante dudas mantener Lite experimental.
- P0 ThinkNode M1. Preparar /ext con datos de Companion y un archivo testigo
  ajeno a /ext/bbs. Verificar que apagar, reparar y resetear conservan el testigo.
  Probar ausencia y fallo de montaje. El reset de BBS jamás debe formatear /ext.
- P1 T1000-E Companion para acceso, mensajes y rutas, RAK4631, ProMicro LR2021,
  placas ESP32 de 4 y 8 MiB. P2 segundo repetidor para sync, retirada y colisiones.
- En cada transición comprobar clave pública, ACL, radio, prefs, bonds, repetición
  y administración antes de intentar reparar la BBS. Registrar limitaciones ya
  presentes en bootloaders sin rollback. Medir el tiempo hasta recuperar la radio.
- Activar solo en laboratorio. En flash interna virgen usar `mc.bbs.reset confirm`,
  `mc.bbs.status` y luego `mc.bbs.enable on`. Comprobar que un usuario ordinario
  no puede iniciar mantenimiento. Interrumpir el reset y repetirlo tras reiniciar.
  Confirmar que el reset desactiva BBS y sync, elimina cuentas y enlaces BBS,
  conserva identidad y contraseña, y permite crear tablones compartidos nuevos.
  Tras reset se genera un nuevo nonce `publication` (derivado con la identidad BBS) que
  permite reincorporarse a tablones compartidos existentes sin reutilizar secuencias previas.
- Corromper solo datos BBS de laboratorio. Probar registros truncados, contadores
  erróneos, archivos temporales completos e incompletos, nombres sin terminador y
  volumen lleno. `mc.bbs.repair` funciona con el servicio parado. Consultar
  `mc.bbs.status` hasta el resultado. Una reparación parcial debe poder repetirse.
  Intentar OTA durante mantenimiento, cancelar una OTA y comprobar el retorno del servicio.
- Medir flash firmada, RAM estática, máximos de pila (incluido el worker),
  consumo en reposo, latencia durante compactación, escrituras y capacidad para
  mensajes de 40, 100 y 200 caracteres. Comprobar rotación al 90%, todos los posts
  fijados, correo privado, saturación de /ext y pérdida de alimentación.

## Límites para la revisión

La protección de una reserva interna depende del bootloader concreto. La guarda OTA
de ESP32 (`wifi_ota.c` + `OtaCompat.h`) comprueba tamaño, cabecera MCUboot y la etiqueta
de compatibilidad `ZTCOTA1:` (placa y tamaño de `slot0_partition`), permitiendo imágenes
heredadas sin etiqueta para conservar la ruta de retorno desde `1.19.0-ztc.1`. La autenticación
criptográfica sigue delegada en MCUboot.
El reset interno usa mkfs lógico. La reparación conserva archivos con cabecera o primer
registro dañados, y recorta colas truncadas o identificadores duplicados cuando existen
registros iniciales válidos. Los errores en otros archivos pueden impedir que termine.
Verificar el comportamiento de roles y borrado general con /ext.
Si falla el aislamiento, mantener el perfil interno excluido y discutir por separado
la variante V4.3 con dos slots de 3 MiB y almacenamiento dedicado.

## Resultados de validación por software (pre-hardware)

### Correcciones cerradas (R02–R12)

- **R02**: Etiqueta `ZTCOTA1:` (`OtaCompat.h`, `wifi_ota.c`) verificada en streaming durante
  la subida HTTP OTA para rechazar firmwares de otra placa o mapa de `slot0_partition`.
- **R03**: Eliminado el formateo automático al cambiar de rol en `ZephyrDataStore`,
  `RepeaterDataStore`, `main_observer`, `main_kiss_modem` y `server_main_common`; `erase`
  explícito conserva el borrado completo de fábrica.
- **R04**: `Backend::probe()` distingue archivo ausente (`0`), presente (`1`) y error de
  E/S (`< 0`), impidiendo crear o sobrescribir datos ante fallos de montaje/lectura.
- **R05 / R06**: `mc.bbs.reset confirm` valida primero `/ext` en QSPI antes de persistir
  preferencias; el nonce `publication` permite volver a unirse a tablones compartidos tras reset.
- **R07**: `recoverPacked()` detecta duplicados y recupera prefijos válidos ante colas
  truncadas en archivos confirmados; `BbsStore::repair()` cubre también `wall.dat`,
  `polls.dat` y `bulletins.dat` en perfil completo.
- **R08**: `pauseBbsForFlash()` / `resumeBbsAfterOta()` aplicados también a `start dfu`,
  `start ota` repetido y error en `erase`.
- **R09 / R11**: `fitsExternalWrite()` acota escrituras LittleFS en `/ext`; `bbs_layout.py`
  exige los intervalos exactos de `bbs_data` de ADR 0042 y `boot_partition` en `0x0`.
- **R12**: Añadidos tests unitarios `ZTC-BBS-PROBE-001`, `ZTC-BBS-REPAIR-003`,
  `ZTC-BBS-PUB-001`, `ZTC-BBS-STOR-001`, `ZTC-OTA-001` y `tests/unit/test_bbs_layout.py`.

### Tests automáticos ejecutados

- Host C++ (`python3 tests/run.py run` y `ASAN_OPTIONS=detect_leaks=0 python3 tests/run.py run --sanitize` en macOS arm64): **628/628** superados (`detect_leaks=1` aborta en Clang macOS; ejecutar `--sanitize` completo con LSan en Linux).
- Validación de mapa (`tests/unit/test_bbs_layout.py`): **2/2** suites (casos positivos y negativos nRF52 + ESP32) superadas.
- Manifiestos (`python3 zephcore/scripts/board_manifest.py check`): **47 manifiestos, 0 errores**.
- Auditoría (`sync_audit.py` contra `1.19.0-zephcore` / `dev`): **0 líneas upstream perdidas, 0 tests perdidos**.

### Compilaciones y comprobación `bbs_layout.py`

| Placa / Perfil | Flash usada | RAM usada | Límite / Resultado `bbs_layout.py` |
|---|---:|---:|---|
| `rak4631` repetidor (`zephtacore`) | 346,628 B | 108,132 B | `0x7aa04 < 0xd0000` (OK) |
| `rak4631` companion (`zephtacore`) | 472,344 B | 231,400 B | `0x99518 < 0xd0000` (OK) |
| `promicro_sx1262` repetidor estándar | 346,940 B | 108,708 B | `0x7ab3c < 0xd0000` (OK) |
| `promicro_sx1262` repetidor `bbs_lite.conf` (experimental) | 386,376 B | 119,972 B | `0x84548 < 0xa8000` (OK) |
| `thinknode_m1` repetidor QSPI (`zephtacore`) | 435,748 B | 176,492 B | `0x90624 < 0xd0000` (OK) |
| `heltec_wifi_lora32_v43` repetidor estándar (sysbuild) | 961,940 B (962,108 B firmada) | 301,352 B (`dram0_0_seg`) | límite 8,146,944 B (OK) |
| `heltec_wifi_lora32_v43` repetidor `bbs_internal_16.conf` (experimental, sysbuild) | 1,038,756 B (1,038,924 B firmada) | 348,304 B (`dram0_0_seg`, 91.50%) | límite 3,145,728 B (OK) |

### Simulación MeshBench (`rak4631` en Renode)

Ejecutado con los artefactos compilados `rak4631` repetidor (`1af9d7fd...`) y companion (`4cdf208d...`): **7/7 casos seleccionados superados** (`candidate`, `persistence`, `chain`, `mixed_chain`, `companion`, `relayed_interop`, `remote_admin`).

### Prueba MCUboot ESP32-S3 en QEMU (`heltec_wifi_lora32_v43` + `bbs_internal_16.conf`)

Ejecutado directamente con `qemu-system-xtensa` (`v9.2.2_meshbench_sx1262_16`) del paquete MeshBench sobre una imagen raw de 16 MiB (`mcuboot` en `0x00000` + `zephyr.signed.bin` en `0x10000` y `0x7D6000`):

- **Arranque y actualización real MCUboot (`OVERWRITE_ONLY_FAST`)**: ROM ESP32-S3 + MCUboot detectó 16 MiB, ejecutó `slot1 -> slot0` (`0xfda4c` bytes), escribió el trailer exclusivamente en `6 / 22` sectores de la reserva `[0x7C0000, 0x7D6000)` y saltó a `slot0` (`0x10000`).
- **Aislamiento de particiones verificado byte a byte**: `bbs_data` (`[0x310000, 0x7C0000)`, 1200 sectores de 4 KiB), `NVS` (`0xF9C000`) y `LittleFS` (`0xFA0000`) permanecieron **100 % idénticos** tras la actualización de MCUboot; en el arranque inicial Zephyr inicializó `NVS` y formateó `littlefs/` en `0xFA0000` sin tocar `bbs_data`.
- **Límite de QEMU en V4.3**: el CLI completo de la aplicación Zephyr no llegó a responder en QEMU porque `heltec_wifi_lora32_v43` usa `usb_serial_jtag` (stub sin salida en QEMU) y la inicialización de Quad PSRAM (`E (quad_psram)`) + calibración WiFi PHY (`PHY: error: pll_cal exceeds 2ms!!!`) + SX1262 sin modelo SPI conectado impiden alcanzar el prompt incluso desactivando WiFi/PSRAM o pasando `-m 2M` (que rompe la verificación de `slot0` en MCUboot). La prueba interactiva de `mc.bbs.*` y WiFi HTTP OTA sigue requiriendo V4.3 física.

### Pendiente exclusivamente en hardware real

- Doble ciclo OTA consecutivo en Heltec V4.3 física (desde `1.19.0-ztc.1` y entre builds nuevos, con WiFi OTA y reserva interna activa/llena).
- Auditoría de bootloaders reales en ProMicro (Adafruit DFU single-bank / dual-bank, GDFU, retorno a imágenes `> 0xa8000`).
- Pruebas físicas de QSPI en ThinkNode M1 (archivo testigo fuera de `/ext/bbs`, fallo de montaje y cortes de alimentación en `repair`/`reset`/`compact`).
- Compilación adicional de placas P1/P2 (`promicro_lr2021`, `rak4631`, `t1000_e`, Heltec V3 8 MiB, XIAO S3/C3/C6 4 MiB) y medición de pila/consumo en laboratorio.
