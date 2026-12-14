# Comprobaciones de la BBS para 1.19.0-ztc.2

Candidato en `dev`, sin publicación. La base etiquetada en liquidraver/ZephCore es
`1.19.0-zephcore`. No se ha incorporado la rama de desarrollo de upstream.
La compatibilidad Meshtastic reside en `helpers/meshtastic`, `MtRelayPort` y los adaptadores
de los roles. La revisión de la BBS no actualiza la pila de radio.

## Compilaciones de manifiesto

| Equipo y rol | Resultado | Límite de la prueba |
|---|---|---|
| Heltec V4.3 repetidor | Imagen de aplicación de 1.038.004 bytes frente a 1.038.596. DRAM interna de 353.024 frente a 354.720 bytes | Sysbuild y MCUboot. Multimedia desactivada. No se ha flasheado. |
| RAK4631 Companion | 471.788 bytes de flash y 230.952 de RAM | Cliente. No aloja el servidor. |
| RAK4631 repetidor | 346.648 bytes de flash y 107.748 de RAM | Sin servidor BBS. Quedan 154.396 bytes de RAM en el mapa de enlace. |

El RAK4631 reserva la aplicación hasta 0xd0000, NVS desde 0xd0000, los 128 KiB de
`/lfs` desde 0xd4000 y UF2 desde 0xf4000. No hay volumen libre dedicado a la BBS.
Reducir los máximos de mensajes no crea ese volumen. En una variante con almacenamiento
independiente se podrían reducir usuarios, sesiones, tablones y correo, conservando el
formato de los registros. No activar sobre `/lfs` ni mover UF2.

La Heltec V4 de 16 MiB es candidata para una prueba separada. Sus dos ranuras OTA
de 0x7c6000 llegan hasta NVS en 0xf9c000. El mapa de la V4.3 usa dos de 0x5c0000
y dedica el intervalo 0xb90000–0xf9c000 a la BBS. Adoptarlo exige actualizar
MCUboot por USB y verificar el cambio de mapa en todos los roles. El firmware
actual conserva el mapa de la V4.

## Antes de publicar

- Probar migración USB, actualización posterior, conservación de identidad y bonos BLE,
  reanudación tras cortar alimentación y rotación con el volumen real al 90%.
- Probar dos repetidores autorizados, desconexión y convergencia. El borrado por autor
  solo existe en tablones locales. Un alias remoto no acredita autoría.
- Comprobar que una BBS privada no emite resúmenes ni tras cambiar el acceso. Contar
  anuncios en Public con el receptor y revisar el tiempo de aire.
- Verificar selección y cambio de Companion y BBS, escritura y lectura en sala por NUS,
  acceso de solo lectura y dos teléfonos reales. Las vistas de sala y vecinos están
  en la terminal. La interfaz compartida de móvil y web todavía no alcanza esa cobertura.
- Revisar los riesgos de `odd/review-ledger.md`. Siguen presentes
  `TLS_PEER_VERIFY_NONE` en MQTT (T20), el tratamiento del fallo de entropía (T21),
  la actualización de nombre y rol antes de comprobar la clave en `onNodeInfo` (T22),
  la semilla del RTC al arrancar (T23) y la distinción entre volumen vacío y error
  de lectura antes de formatear (T24). T25 necesita evidencias de los controladores.
  T26 conserva huecos de matriz y de cobertura de CLI.
- Antes de publicar, asignar una versión nueva en CMake y verificar que el flujo de
  publicación no reemplaza la prerelease anterior.
