# Entrega de almacenamiento BBS para Claude

Rama `codex/bbs-safe-storage` desde `dev` en `83eedb0f`. Referencia publicada
`1.19.0-ztc.1` en `3ab96427`. El desarrollo de esta rama se entrega sin compilar,
sin ejecutar los tests y sin tocar placas. Todas las comprobaciones siguientes quedan pendientes.
Consultar [ztc ADR 0042](../adr/ztc/0042-bbs-safe-storage.md) para los límites físicos.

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
  Tras reset la incorporación a IDs externos queda bloqueada para evitar reutilizar secuencias.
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
de laboratorio comprueba tamaño y cabecera. La autenticación sigue delegada en MCUboot.
No existe identificación universal de la placa de destino en las imágenes antiguas.
El reset interno usa mkfs lógico. La reparación conserva archivos ambiguos y no intenta
adivinar los bytes de un registro roto. Los errores en otros archivos pueden impedir
que termine. Verificar el comportamiento de roles y borrado general con /ext.
Si falla el aislamiento, mantener el perfil interno excluido y discutir por separado
la variante V4.3 con dos slots de 3 MiB y almacenamiento dedicado.
