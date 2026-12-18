# Entrega y estado de validación de almacenamiento BBS

Rama `dev` (integrada desde `codex/bbs-safe-storage`).
Referencia publicada `1.19.0-ztc.1` en `3ab96427`. Se han cerrado los hallazgos de revisión
R02–R12 y ejecutado las pruebas de host, empaquetado, compilación comparativa, simulación
MeshBench y la validación USB + Wi-Fi AP HTTP OTA en **Heltec V4.3** física; siguen pendientes
el llenado al 90 % / pines en placa V4.3 y las pruebas físicas de ProMicro y ThinkNode M1.
Consultar [ztc ADR 0042](../adr/ztc/0042-bbs-safe-storage.md) para los límites físicos,
[FOLLOW_UP_BACKLOG.md](FOLLOW_UP_BACKLOG.md) para el backlog unificado de tareas pendientes,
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
4. Promover únicamente perfiles con compatibilidad demostrada: **Heltec V4.3** repetidor queda
   promocionada mediante `bbs_internal_16: true` en su `zephcore.yml` (BBS apagada por defecto hasta
   `mc.bbs.enable on`, Companion intacto). ProMicro y el resto de perfiles internos continúan fuera
   de publicación mientras falte su validación física. La publicación del tag se decide aparte.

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

- Host C++ (`python3 tests/run.py run` y `ASAN_OPTIONS=detect_leaks=0 python3 tests/run.py run --sanitize` en macOS arm64; `tests.yml` `quick` `49904033274` en `ubuntu-24.04` GCC 13.3 `--sanitize` tras corregir `ZTC-BBS-037`): **630/630** superados (`ZTC-BBS-DYN-001` y `ZTC-BBS-DYN-002` incluidos).
- CI `build.yml` (`49891131129`, con Heltec V4.3 promocionada): **verde** (`build-nrf`, `build-esp32-companions`, `build-esp32-repeaters`, `build-swd`).
- Validación de mapa (`tests/unit/test_bbs_layout.py`): **2/2** suites (casos positivos y negativos nRF52 + ESP32) superadas.
- Manifiestos (`python3 zephcore/scripts/board_manifest.py check`): **47 manifiestos, 0 errores**.
- Auditoría (`sync_audit.py` contra `1.19.0-zephcore` / `dev`): **0 líneas upstream perdidas, 0 tests perdidos**.

### Compilaciones y comprobación `bbs_layout.py`

| Placa / Perfil | Flash usada | RAM usada | Límite / Resultado `bbs_layout.py` |
|---|---:|---:|---|
| `rak4631` repetidor (`zephtacore`) | 346,628 B | 108,132 B | `0x7aa04 < 0xd0000` (OK) |
| `rak4631` companion (`zephtacore`) | 472,344 B | 231,400 B | `0x99518 < 0xd0000` (OK) |
| `promicro_sx1262` repetidor estándar | 346,940 B | 108,708 B | `0x7ab3c < 0xd0000` (OK) |
| `promicro_sx1262` repetidor `bbs_lite.conf` (experimental) | 386,568 B | 119,972 B | `0x84608 < 0xa8000` (OK) |
| `thinknode_m1` repetidor QSPI (`zephtacore`) | 435,876 B | 171,244 B | `0x906a4 < 0xd0000` (OK; `-5,248 B` RAM tras pasar `wall.dat` a disco) |
| `heltec_wifi_lora32_v43` repetidor estándar (sysbuild) | 961,972 B (962,140 B firmada) | 301,352 B (`dram0_0_seg`, 79.16 %) | límite 8,146,944 B (OK, `ZTCOTA1:` en `0xdd41e`) |
| `heltec_wifi_lora32_v43` repetidor `zephtacore` promocionado (`bbs_internal_16: true`, sysbuild) | — (1,038,972 B firmada) | 313,304 B (`dram0_0_seg`, 82.30 %, +80.1 KiB en PSRAM) | límite 3,145,728 B (OK en `bbs_layout.py esp32` sin `--experimental`; 128 usuarios, 4096 posts/tablón, 256 correos, 64 muro) |
| `heltec_wifi_lora32_v43` companion (`zephtacore`, sysbuild) | 1,101,812 B (1,101,980 B firmada) | 297,928 B (`dram0_0_seg`, 78.26 %) | límite 8,146,944 B (OK; sin `bbs_data`) |
| `heltec_wifi_lora32_v4` repetidor estándar (control, sysbuild) | — (962,028 B firmada) | — | límite 8,146,944 B (OK; sin auto-inclusión de `bbs_internal_16`) |
| `heltec_wifi_lora32_v43` + `bbs_internal_16.conf` + `bbs_feeds.conf` + `zephtacore.conf` | — (1,183,724 B firmada) | 354,328 B (`dram0_0_seg`, 93.08 %, +51.1 KiB en PSRAM) | límite 3,145,728 B (OK tras mover `BbsRam` a PSRAM; antes desbordaba DRAM por `9,536 B`) |
| `heltec_wifi_lora32_v3` `bbs_internal_8.conf` (experimental, sysbuild) | — (1,038,476 B firmada) | 356,208 B (`dram0_0_seg`, 93.57 %) | límite 2,097,152 B (OK; `-5,248 B` DRAM tras pasar `wall.dat` a disco) |
| `xiao_esp32s3` `bbs_internal_4.conf` (experimental, sysbuild) | 946,996 B (947,164 B firmada) | 305,144 B (`dram0_0_seg`, 80.16 %) | límite 1,572,864 B (OK) |
| `xiao_esp32c3` `bbs_internal_4.conf` (experimental, sysbuild) | 950,500 B (950,668 B firmada) | 303,680 B (`dram0_0_seg`, 84.31 %) | límite 1,572,864 B (OK) |
| `xiao_esp32c6` `bbs_internal_4.conf` (experimental, sysbuild) | — (1,033,180 B firmada) | — | límite 1,572,864 B (OK) |
| `promicro_lr2021` repetidor `bbs_lite.conf` (experimental) | 359,080 B | 119,972 B | `0x7daa8 < 0xa8000` (OK, `sd-req=[0x00B6]`) |
| `t1000_e` repetidor `bbs_lite.conf` (experimental) | 355,324 B | 121,188 B | `0x7dbfc < 0xa8000` (OK, `sd-req=[0x0123]`) |

Hallazgos cerrados durante la matriz de compilación:
- **Heltec V3 (`RepeaterBbs.cpp`)**: `CONFIG_SPIRAM_ALLOW_BSS_SEG_EXTERNAL_MEMORY` queda `=y` en ESP32-S3 aunque no exista PSRAM (`CONFIG_SOC_FAMILY_ESPRESSIF_SPIRAM` desactivado), enviando `.ext_ram.bss.bbs_index` a `IDT_LIST` (+8,216 B de desbordamiento). Corregido exigiendo ambos símbolos (`IS_ENABLED(CONFIG_SOC_FAMILY_ESPRESSIF_SPIRAM)`).
- **`ZTCOTA1:` (`wifi_ota.c`)**: `ld --gc-sections` descartaba `ztc_ota_self_tag` al tener solo `__attribute__((used))` sin referencia en código. Corregido leyendo los campos esperados mediante `const struct ztc_ota_tag *volatile`.
- **Offload PSRAM en ESP32-S3 con SPIRAM (`RepeaterMesh.h`, `RepeaterBbs.cpp`)**: `RepeaterMesh::_bbs_ram` (`_bbs_peers`, `_bbs_sync`, `_bbs_store`, `_bbs_engine`) y `s_bot_job` pasan a `.ext_ram.bss.bbs`, con rebote por buffer SRAM de 256 B en toda lectura/escritura Flash de `ZephyrBbsBackend`. Validado en Heltec V4.3 física (`enable on`, `mc.bbs.post`, `mc.bbs.stats`, `enable off`, `mc.bbs.repair` -> `checked=1 fixed=0`).
- **Pruebas negativas de enlace**: con reserva `bbs_data` ampliada (`EXTRA_DTC_OVERLAY_FILE`), ESP32-S3 falla por `bbs_reservation.ld` (`Firmware overlaps the BBS reservation`) y `promicro_sx1262` falla con `section 'text' will not fit in region 'FLASH' (overflowed by 214344 bytes)`.

### Comparativa convencional `1.19.0-ztc.1` (`3ab96427`) vs `dev`

| Placa / Rol | `1.19.0-ztc.1` Flash / RAM | `dev` Flash / RAM | Delta |
|---|---:|---:|---|
| `heltec_wifi_lora32_v43` rep (`zephtacore`) | 961,916 B firmada / 300,864 B | 962,140 B firmada / 301,352 B | +224 B / +488 B |
| `heltec_wifi_lora32_v43` comp (`zephtacore`) | 1,101,756 B firmada / 297,784 B | 1,101,980 B firmada / 297,928 B | +224 B / +144 B |
| `promicro_sx1262` rep (`zephtacore`) | 346,340 B / 108,305 B | 346,932 B / 108,721 B | +592 B / +416 B (`0x7ab3c`) |
| `promicro_sx1262` comp (`zephtacore`) | 470,164 B / 231,989 B | 471,616 B / 232,453 B | +1,452 B / +464 B (`0x99250`) |
| `thinknode_m1` rep (`zephtacore`, QSPI BBS) | 357,364 B / 113,205 B | 435,732 B / 176,552 B | +78,368 B / +63,347 B (`0x90624`) |
| `thinknode_m1` comp (`zephtacore`) | 485,148 B / 236,929 B | 486,592 B / 237,393 B | +1,444 B / +464 B (`0x9ccd0`) |
| `heltec_t114` rep (`zephtacore`, control) | 350,276 B / 116,392 B | 350,868 B / 116,808 B | +592 B / +416 B (`0x7ba98`) |
| `heltec_t114` comp (`zephtacore`, control) | 474,932 B / 209,532 B | 476,312 B / 209,996 B | +1,380 B / +464 B (`0x9a49c`) |

### Simulación MeshBench (`rak4631` en Renode)

Ejecutado con los artefactos compilados `rak4631` repetidor (`1af9d7fd...`) y companion (`4cdf208d...`): **7/7 casos seleccionados superados** (`candidate`, `persistence`, `chain`, `mixed_chain`, `companion`, `relayed_interop`, `remote_admin`).

### Prueba MCUboot ESP32-S3 en QEMU (`heltec_wifi_lora32_v43` + `bbs_internal_16.conf`)

Ejecutado directamente con `qemu-system-xtensa` (`v9.2.2_meshbench_sx1262_16`) del paquete MeshBench sobre una imagen raw de 16 MiB (`mcuboot` en `0x00000` + `zephyr.signed.bin` en `0x10000` y `0x7D6000`):

- **Arranque y actualización real MCUboot (`OVERWRITE_ONLY_FAST`)**: ROM ESP32-S3 + MCUboot detectó 16 MiB, ejecutó `slot1 -> slot0` (`0xfda4c` bytes), escribió el trailer exclusivamente en `6 / 22` sectores de la reserva `[0x7C0000, 0x7D6000)` y saltó a `slot0` (`0x10000`).
- **Aislamiento de particiones verificado byte a byte**: `bbs_data` (`[0x310000, 0x7C0000)`, 1200 sectores de 4 KiB), `NVS` (`0xF9C000`) y `LittleFS` (`0xFA0000`) permanecieron **100 % idénticos** tras la actualización de MCUboot; en el arranque inicial Zephyr inicializó `NVS` y formateó `littlefs/` en `0xFA0000` sin tocar `bbs_data`.
- **Límite de QEMU en V4.3**: el CLI completo de la aplicación Zephyr no llegó a responder en QEMU porque `heltec_wifi_lora32_v43` usa `usb_serial_jtag` (stub sin salida en QEMU) y la inicialización de Quad PSRAM (`E (quad_psram)`) + calibración WiFi PHY (`PHY: error: pll_cal exceeds 2ms!!!`) + SX1262 sin modelo SPI conectado impiden alcanzar el prompt incluso desactivando WiFi/PSRAM o pasando `-m 2M` (que rompe la verificación de `slot0` en MCUboot). La prueba interactiva de `mc.bbs.*` y WiFi HTTP OTA sigue requiriendo V4.3 física.

### Validación en hardware físico Heltec V4.3 (`MAC f8:5b:1b:a5:f8:48`, Flash 16 MiB Boya, 2 MB PSRAM)

- **Restauración desde mapa experimental de `dev`**: la placa tenía MCUboot del 7 dic (`slot1=0x5d0000`, `bbs=0xb90000`) con `ZBBS V4.3` y clave `A791369E...`. Se restauró por USB (`esptool`) el MCUboot histórico (`3ab96427`, `slot1=0x7d6000`) conservando `NVS` (`0xF9C000`) y `LittleFS` (`0xFA0000`); arrancó con identidad, radio `869.618,62.5,7,6` y 2 entradas ACL intactas.
- **Actualizaciones MCUboot reales (`slot1 -> slot0`, `OVERWRITE_ONLY_FAST`)**:
  - `1.19.0-ztc.1 -> dev (bbs_internal_16.conf)`: identidad, ACL y `prefs.json` conservados; con `cfg=1` y `bbs_data` virgen (`0x310000`) el repetidor arrancó sin autoformatear ni reiniciar (`mc.bbs.status`: `full /bbs cfg=1 state=mount-failed err=-14 ... mc.bbs.reset`, `mc.bbs.stats`: `Error: BBS off; mc.bbs.status`).
  - Segundo ciclo `dev -> dev` con BBS activa (`56/4800KiB`, `u=0 b=4`): lectura directa por `esptool` confirmó **0 sectores cambiados** en cabecera (`0x310000..0x330000`) y cola (`0x7B0000..0x7C0000`) de `bbs_data`, con trailer limitado a la reserva `[0x7C0000, 0x7D6000)`.
  - Vuelta `dev -> 1.19.0-ztc.1` por MCUboot: arranque limpio con `ZBBS V4.3`, `A791369E...` y ACL intactos.
- **Operación BBS, exclusión OTA y ciclo `off/reboot/on`**: probados `mc.bbs.reset` (aviso), `mc.bbs.reset confirm` (`reset-ok`), `mc.bbs.enable on/off`, `mc.bbs.repair` (`repaired err=0`), `mc.bbs.post`/`mc.bbs.del`, reinicio completo con `cfg=0` (`state=off`, radio `869.618,62.5,7,6` operativa sin montar `/bbs`) seguido de `mc.bbs.enable on` (`state=online`, `p=11` conservados), y arranque del SoftAP Wi-Fi OTA (`http://192.168.100.1/update`): durante OTA activa `mc.bbs.status` pasa a `state=ota` y `mc.bbs.repair`/`mc.bbs.reset confirm` devuelven `Error: busy (ota)`; `stop ota` reanuda la BBS en `state=online`.
- **Migración en vivo y subida real HTTP Wi-Fi AP OTA (`ZephCore-OTA`)**:
  - Al actualizar en vivo de `8b1b2d46` a `839761ba`, `wall.dat` migró automáticamente al formato compactado (`used=60 -> 52 KiB`) y `users.dat` (`64 -> 128`) superó `mc.bbs.repair` (`err=0`) conservando los datos previos.
  - Con BBS poblada (`p=11`, `52/4800 KiB`, `full=2465 idx=4096`) y `start ota` activo, la subida por navegador de `heltec_wifi_lora32_v3` (`bbs_internal_8`) fue rechazada por `ZTCOTA1:` (`Error: FAIL`, HTTP 400, sin reinicio); la subida de `heltec_wifi_lora32_v43` (`bbs_internal_16`) completó al 100 %, reinició por MCUboot, confirmó la imagen y reanudó `ZBBS V4.3` con clave `A791369E...`, radio `869.618,62.5,7,6`, 2 entradas ACL y `p=11` mensajes intactos (`state=online`).
- **Corrupción deliberada y recuperación**: tras corromper los 2 superbloques LittleFS (`8 KiB` en `0x310000`), el repetidor arrancó con identidad intacta, diagnosticó `mount-failed err=-14` y volvió a `state=online` (`56/4800KiB`) mediante `mc.bbs.reset confirm` + `mc.bbs.enable on`. (Corromper solo 4 KiB en `0x310000` recuperó automáticamente desde el segundo superbloque en `0x311000`.)
- **Cambio de rol (`Repetidor -> Companion -> Repetidor`)**: Companion (`ZephCore Companion`, CDC-ACM) arrancó sin formatear volúmenes y devolvió el chip al modo descarga con `start dfu`; al volver a flashear el repetidor `bbs_internal_16`, `ZBBS V4.3`, `A791369E...`, ACL y `mc.bbs.status` (`online`, `56/4800KiB`) continuaron intactos.

### Validación en hardware físico ThinkNode M1 (QSPI `/ext/bbs`, `BDAE63AFEBA62C1B`)

- **Bootloader y transición Companion -> Repetidor**: `UF2 Bootloader 0.9.2-OTAFIX2.2-BP1.3` (`S140 6.1.1`). Se flasheó primero Companion (`486,608 B` Flash / `237,360 B` RAM, `0x9ccd0 < 0xd0000`) para inicializar `/ext`, se reentró al bootloader UF2 por toque a 1200 baudios y se flasheó el repetidor (`436,852 B` Flash / `171,244 B` RAM, `0x90a74 < 0xd0000`).
- **Ciclo QSPI `/ext/bbs` sin formatear `/ext`**:
  - Arranque con BBS apagada (`full /ext/bbs cfg=0 state=off err=0`), activación con `mc.bbs.enable on` (`state=online`, `80/1945KiB`, `full=974 idx=2048`).
  - Publicación de 2 mensajes (`p=2`, `84/1945KiB`) y persistencia verificada tras `reboot` completo (`state=online`, `p=2`, `84/1945KiB`).
  - Exclusión entre mantenimiento: durante `mc.bbs.repair` activo (`state=repairing`), `mc.bbs.reset` devolvió `Error: busy (repairing)`; al finalizar `mc.bbs.repair` devolvió `repaired err=0`.
  - `mc.bbs.reset` mostró aviso y `mc.bbs.reset confirm` limpió solo `/ext/bbs` (`state=reset-ok`) sin formatear `/ext`: al reactivar con `mc.bbs.enable on`, el volumen conservó los `80 KiB` previos ajenos a la BBS (`p=0`, `state=online`) y se dejó apagada (`mc.bbs.enable off`).

### Sincronización LoRa real (Heltec V4.3 ↔ ThinkNode M1)

- **Configuración temporal de RF:** `869.618,500,7,5` en ambos nodos (`set tx 10` en M1), ya que en `62.5 kHz` cada trama `Discover` (`287 ms` de aire) impone ~4 min 47 s de espera por `AIRTIME_SCALE = 1000`.
- **Convergencia bidireccional (`128:LabSync`, ID `eed067fd465039961f98bb352e2a8e60`):**
  - La Heltec V4.3 recibió el mensaje #1 publicado desde el ThinkNode M1 en `82 s` (`ok=3s ago`, `error=-`, `tx=4`, `air=142ms`).
  - El ThinkNode M1 convergió al mensaje #2 publicado desde la Heltec V4.3 en `262 s` (`128:LabSync(2)` confirmado en ambos nodos).
- **Prueba R06 tras `mc.bbs.reset confirm` en M1:**
  - `mc.bbs.reset confirm` → `state=reset-ok` → `mc.bbs.enable on` → `mc.bbs.sync.board.join` (`#128`) → `peer.add` → `sync.enable on` completaron sin error (sin el bloqueo permanente anterior).
  - La convergencia RF tras el reset no llegó a completarse en la ventana de `420 s`: se detectó que `bbsSyncReset()` no reinicia `link.discover_after` (M1 tuvo que agotar `213 s` del *cooldown* de `15 min` antes de transmitir) y la V4.3 sufrió un reinicio inesperado a los `248 s` (además de requerir reconexión física USB en macOS para recuperar `usb_serial_jtag` tras `reboot` por software).
- **Documentación y suites añadidas:** protocolo completo en [BBS_SYNC.md](BBS_SYNC.md); suites automatizadas en `tests/meshbench/test_bbs.py` (10 casos multi-nodo en Renode `RAK4631`) y `tests/meshbench/test_esp32s3_mcuboot.py` (aislamiento de `bbs_data`/`NVS`/`LittleFS` en MCUboot QEMU ESP32-S3).
- **Fix aplicados tras prueba R06 y depuración de pila:**
  - `link.discover_after = 0;` en `RepeaterMesh::bbsSyncReset()` ([RepeaterBbsSync.cpp](../../zephcore/app/RepeaterBbsSync.cpp#L118)) y promoción de un pull activo `Discover` a `Summary` al recibir `Discover` del par ([RepeaterBbsSync.cpp](../../zephcore/app/RepeaterBbsSync.cpp#L370-L377)).
  - Reducción de pila en `RepeaterBbsSync.cpp` (-2,4 KB en `digest()` con `SHA256` incremental + `sharedForEachKey()`, -1,2 KB en `Page` con `sharedPage()` / `sharedWants()`) y descarte de `reply` obsoletos sin marcar `error=send` espurio (`ZTC-BBS-SYNC-STACK-001`, host tests **631/631**).
  - **R06 completado en hardware real (`tempradio 869.618,500,7,5,30`, Heltec V4.3 ↔ ThinkNode M1):** tras `mc.bbs.reset confirm` + `board.join` en M1 (arranque escalonado `10 s`), M1 recuperó los 2 mensajes existentes desde V4.3 en **`278 s`** (`128:LabSync(2)`, `error=-`, sin reinicios) y publicó un 3.er mensaje que convergió en V4.3 en **`213 s`** (`128:LabSync(3)`).
- **Resultados en MeshBench/Renode (`RAK4631` + `bbs_lite.overlay`, `160 KiB` `/bbs`) y QEMU ESP32-S3:**
  - `test_bbs[bbs_lifecycle_isolation]` **PASSED**: en flash virgen `mc.bbs.enable on` devuelve `Error: mount-failed`, `mc.bbs.reset confirm` inicializa `/bbs`, 2 posts persisten tras `reboot`, `mc.bbs.repair` completa (`repaired err=0 checked=2 fixed=0`), `reset confirm` conserva `BbsIso` y el repetidor sigue reenviando `Alice -> Relay -> Bob`.
  - `test_bbs[bbs_private_no_public_leak]` **PASSED**: `mc.bbs.access private` no emite tráfico al canal `Public`.
  - `test_bbs[bbs_companion_dm]` **PASSED**: descubrimiento de repetidor BBS desde Companion `rak4631`.
  - `test_bbs[bbs_sync_pair]` **PASSED (`436.67 s`)**: convergencia bidireccional completa (`From A1` y `From B2`, `p=2` y `error=-` en `NodeA` y `NodeB`) dentro del primer barrido (`< 512 s` simulados).
  - **Emulación `bbs_lite` (`160 KiB`, `rak4631` + `bbs_lite.conf`/`overlay`):** **PASSED (`9m28s`)**: en flash virgen `mc.bbs.enable on` → `mount-failed`; `mc.bbs.reset confirm` → `enable on` (`lite /bbs`, `24/160KiB`); `mc.bbs.sync.key` → `unknown command`; tras publicar `140` mensajes, rotó limpiamente al presupuesto de archivo (`total / 10 - 2 * block = 8.192 B`) manteniendo `1:General(134)` (`p=134`, `36/160KiB`), persistió tras `reboot` y superó `mc.bbs.repair` (`repaired err=0 checked=134 fixed=0`) y `mc.bbs.reset confirm`.
  - **Causa raíz del bloqueo a `~536 s` en Renode (`bbs_sync_reset_rejoin` y suites multi-barrido `> 512 s`):** un script diagnóstico por pasos de `30 s` demostró que a `now_ms = 553910` ambos nodos independientes (`NodeA` y `NodeB`) saltan simultáneamente exactamente `+131,072 s` (`2^32 / 32,768 Hz`) en `k_uptime_get()` tras el desbordamiento de 24 bits del contador `RTC1` de nRF52840 (`2^24 / 32,768 Hz = 512.0 s` tras el arranque), deteniendo temporizadores y consola en Renode. No es un fallo del firmware ZephtaCore (R06 está validado en hardware real `V4.3 ↔ M1`); los casos multi-barrido `> 512 s` (`bbs_sync_reset_rejoin`, `bbs_sync_chain_3nodes`, `bbs_sync_route_recovery`, `bbs_sync_peer_revoke`, `bbs_sync_window_32`, `bbs_sync_mesh_4bbs`) requieren parchear el wrap de 24 bits en `NRF52840_RTC` de Renode.
  - **QEMU ESP32-S3 (`tests/meshbench/test_esp32s3_mcuboot.py`, `Heltec V4.3` `--sysbuild`):** **PASSED (`1 passed in 1.46 s` bajo `pytest`)**: con `-serial null`, sondeo determinista de `SLOT1_END - 16 == 0xFF * 16` (`1.43 s`, antes de que la app arranque y formatee `LittleFS` sobre bytes centinela) y aserciones booleanas (evitando el `difflib` de `pytest` sobre 384 KiB), MCUboot completó `OVERWRITE_ONLY_FAST` (`slot0 == app: True`, tráiler `slot1` borrado) dejando `bbs_data`, `NVS` y `LittleFS` byte a byte intactos.
- **Medición diagnóstica en placa (`CONFIG_ZEPHCORE_MEM_STATS=y` + `CONFIG_ZEPHCORE_LOOP_WAKE_STATS=y`, Heltec V4.3):**
  - Picos de pila tras `post`, `del`, `enable off`, `repair` (`repaired err=0 checked=13 fixed=0`) y `enable on`:
    - `main` (`8192 B`): `peak=5780 B` (`free=2412 B`, 70,6 %)
    - `bbs` (`4096 B`): `peak=2740 B` (`free=1356 B`, 66,9 %)
    - `sx126x_dio1` (`2560 B`): `peak=692 B` (`free=1868 B`)
    - `sysworkq` (`4096 B`): `peak=308 B` (`free=3788 B`)
    - `wifi` (`3584 B`): `peak=1604 B` (`free=1980 B`)
    - `idle` (`1024 B`): `peak=212 B` (`free=812 B`)
  - Actividad en reposo (`30 s`): **BBS ON** `wakes=48 up=67s` (`0,72/s`) vs **BBS OFF** `+27 wakes` en `37 s` (`75 up=104s`, `0,73/s`, sin sondeo de BBS en reposo).
  - Imagen limpia restaurada en `slot0` y verificada (`869.618,62.5,7,6`, `cfg=1 state=online`, `1:General(11)`).
- **Restauración:** ambos nodos devueltos a `869.618,62.5,7,6` (`tx=22` y `mc.bbs.enable off` en M1; par eliminado y `sync=off` en V4.3 conservando `1:General(11)`).

### Pendiente exclusivamente en hardware real y CI final

- Pruebas físicas en Heltec V4.3 con volumen BBS lleno al 90 % y fijado (`/sys pin` por DM desde otro nodo).
- Auditoría de bootloaders reales en ProMicro (Adafruit DFU single-bank / dual-bank, GDFU, retorno a imágenes `> 0xa8000`).
- Pruebas físicas destructivas adicionales de QSPI en ThinkNode M1 (archivo testigo explícito con ruta conocida, fallo de montaje y cortes de alimentación en `repair`/`reset`/`compact`).
- Medición de consumo con BBS apagada vs. encendida y máximos de pila en laboratorio.
