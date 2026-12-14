# Comprobaciones de la BBS para 1.19.0-ztc.2

Candidato en `dev`, sin publicación. La base etiquetada en liquidraver/ZephCore es
`1.19.0-zephcore`. No se ha incorporado la rama de desarrollo de upstream.
La compatibilidad Meshtastic reside en `helpers/meshtastic`, `MtRelayPort` y los adaptadores
de los roles. La revisión de la BBS no actualiza la pila de radio.

## Alcance del servidor

Solo los repetidores con partición `bbs` habilitada pueden alojar la BBS.
`ZEPHCORE_REPEATER_BBS` exige ambas condiciones en `Kconfig.zephtacore`.
La evaluación de una BBS reducida en nRF se limita a imágenes de repetidor.
Las medidas de Companion solo sirven para evaluar el cliente.

## Compilaciones de manifiesto

| Equipo y rol | Resultado | Límite de la prueba |
|---|---|---|
| Heltec V4.3 repetidor | Flash enlazada de 1.037.908 bytes. DRAM interna de 346.632 frente a 353.032 bytes | Sysbuild y MCUboot. Multimedia desactivada. No se ha flasheado. |
| RAK4631 Companion | 472.080 bytes de flash y 231.016 de RAM | Cliente. No aloja el servidor. |
| RAK4631 repetidor | 346.648 bytes de flash y 107.748 de RAM | Sin servidor BBS. Quedan 154.396 bytes de RAM en el mapa de enlace. |

El RAK4631 repetidor reserva la aplicación hasta 0xd0000, NVS desde 0xd0000, los 128 KiB de
`/lfs` desde 0xd4000 y UF2 desde 0xf4000. No hay volumen libre dedicado a la BBS.
Reducir los máximos de mensajes no crea ese volumen. En una variante con almacenamiento
independiente se podrían reducir usuarios, sesiones, tablones y correo, conservando el
formato de los registros. No activar sobre `/lfs` ni mover UF2.

La Heltec V4 de 16 MiB en rol repetidor es candidata para una prueba separada. Sus dos ranuras OTA
de 0x7c6000 llegan hasta NVS en 0xf9c000. El mapa de la V4.3 usa dos de 0x5c0000
y dedica el intervalo 0xb90000–0xf9c000 a la BBS. Adoptarlo exige actualizar
MCUboot por USB y verificar el cambio de mapa en todos los roles. El firmware
actual conserva el mapa de la V4.

## BBS Lite opcional para repetidores nRF52840

El fragmento experimental queda fuera del manifiesto de publicación. La CI lo
compila con los dos mapas. La configuración normal conserva el mapa original.
Para compilar en un árbol preparado, usar `rak4631`, `promicro_sx1262`, `promicro_lr2021` o `t1000_e` como destino.

```sh
west build -b rak4631 zephcore --pristine -- \
  -DEXTRA_CONF_FILE="boards/common/repeater.conf;boards/common/zephtacore.conf;boards/common/bbs_lite.conf"
```

En una instalación limpia, comprobar `mc.bbs.enable` y activar con
`mc.bbs.enable on` solo en una unidad de pruebas. Un ajuste persistido sobrevive
a reinicios. Desactivar el servicio no devuelve el espacio al programa.

Se reservan los últimos 160 KiB de la aplicación para un volumen LittleFS
independiente en `[0xa8000, 0xd0000)` con `bbs_filesystem.dtsi`. Se mantienen
NVS, /lfs, UF2 y el inicio de programa de cada SoftDevice. El perfil admite
8 usuarios, 4 sesiones, 8 tablones (cuatro locales iniciales y cuatro plazas libres), 32 correos,
8 entradas de muro, 2 encuestas y 2 boletines. Sin multimedia ni feeds. La ventana
de sincronización sigue siendo de 32 entradas por tablón compartido.

| Repetidor | Aplicación | Flash sin / con BBS (bytes) | RAM sin / con BBS (bytes) |
|---|---|---:|---:|
| T1000-E SD v7 | 0x27000, 516 KiB | 315744 / 385864 | 109476 / 135780 |
| RAK4631 SD v6 | 0x26000, 520 KiB | 346648 / 416580 | 107748 / 133988 |
| Pro Micro SX1262 SD v6 | 0x26000, 520 KiB | 346960 / 417684 | 108260 / 134244 |
| Pro Micro LR2021 SD v6 | 0x26000, 520 KiB | — / 390408 | — / 134244 |

Las cifras de T1000-E y RAK4631 repetidor corresponden al perfil previo al formato compacto. Las dos Pro Micro se recompilaron con el formato y catálogo definitivos. Esta prueba no valida montaje, capacidad útil, desgaste ni consumo
en ejecución. Antes de publicar este perfil, probar llenado, rotación,
sincronización, corte de corriente y actualización con datos reales de prueba.
Una imagen de otro rol o versión con el mapa anterior podría escribir a partir de
0xa8000 y destruir la BBS. Verificar que todas las imágenes de cambio de rol
respeten el límite y que el cargador conserve el volumen. Hasta entonces mantener
las imágenes de producción sin BBS en estas placas.

## Verificación del formato compacto

Pasaron los 616 casos de host con sanitizadores y 12 casos específicos
del perfil Lite, incluidos los cinco de sincronización. Se comprobaron los
rangos de los UF2 de M1, Pro Micro y T1000-E Companion y la aplicación
firmada dentro de la imagen combinada de V4.3. Sin flasheo ni pruebas de radio.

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

## T1000-E como cliente y referencia de radio, 14 de diciembre de 2026

Esta unidad se mantiene siempre en rol Companion. El objetivo es comparar la
recepción LR11xx y probar el acceso por BLE a una BBS alojada en otro nodo.

Lectura USB de la Companion con LR11xx, sin flashear, reiniciar ni cambiar ajustes.
La placa indica `1.19.0-ztc.1` compilada el 11 de diciembre. La versión y la fecha
no identifican el commit. Mantenía 509/510 contactos y 104/128 KiB de almacenamiento
ocupados en ambos extremos de la observación.

| Contador | 10:55:48 CET | 13:38:44 CET | Incremento |
|---|---:|---:|---:|
| RX de radio | 36466 | 37112 | 646 |
| TX de radio | 578 | 578 | 0 |
| Errores de RX | 18221 | 18594 | 373 |
| MeshCore flood RX | 16253 | 16693 | 440 |
| MeshCore direct RX | 1130 | 1139 | 9 |
| Meshtastic heard | 9388 | 9472 | 84 |
| Meshtastic dropped | 9695 | 9808 | 113 |

Se observó recepción de ambas redes. No se midió la entrega de mensajes.
El contador de errores de LoRaRadio agrega CRC, cabecera y desbordamiento de la cola RX.
Los descartes de Meshtastic tampoco son una medida de pérdida de radio.

El UF2 local de ese día en el árbol de `bbs-full-posts` tiene SHA-256
`f4997c5aad585d13ba862674186b5f3180c20bb6cfa5df75f6dddc48bae301b9`.
Es un candidato sin confirmar. Con los mismos fragmentos de configuración
(`zephtacore.conf` y `bbs_modem.conf`), el ELF local ocupa 446056 bytes de flash
y 241284 de RAM frente a 446296 y 241284 en `8a1f8978`. El módem BLE adicional
no convierte la Companion en servidor. La compilación estándar con solo
`zephtacore.conf` usa 440488 bytes de flash y 232744 bytes de RAM. El coste
del módem es de 5808 bytes de flash y 8540 bytes de RAM. Con él quedan 20860
bytes de RAM fuera de las secciones enlazadas, sin medir el uso real de pilas.

Entre `fork/bbs-full-posts` y `8a1f8978` no hay diferencias en parches de Zephyr,
adaptadores de radio, placa T1000-E, Dispatcher, helpers Meshtastic ni MtRelayPort.
Las referencias locales de Meshtastic (origin/develop 11e3b2801), Jentastic
(4ecf1b210) y MeshtaCore (8d942b36c) usan RadioLib. No se han portado los modos
GFSK ni la detección de varios factores de expansión del LR2021 al LR11xx.

Para comparar sin perder la referencia, conservar esta placa y usar una segunda
T1000-E con la misma configuración y ubicación. En una red de prueba controlada,
enviar desde un tercer nodo una serie numerada por protocolo y comparar los números
recibidos, duplicados, errores y descartes. Intercambiar la posición de las placas
y repetir. Verificar TX por separado con recepción confirmada en el otro extremo.
Repetir con conexión BLE y descarga de tablones para detectar saturación de la cola.


## Validación de recuperación de rutas

La T1000-E Companion con módem y el nuevo seguimiento de ACK enlaza con
446568 bytes de flash y 241284 de RAM. El RAK4631 Companion añade 292 bytes
de flash y 64 de RAM respecto a la compilación anterior.

1. Usar dos V4.3 y un Companion en una red de pruebas. Iniciar sin ruta y
   comprobar el ACK con PATH de la identidad BBS y el retorno recíproco.
2. Con la ruta aprendida, hacer una lectura y verificar envío directo. Retirar
   el salto intermedio dejando disponible otra ruta. Tras caducar el ACK,
   comprobar un solo redescubrimiento y la siguiente lectura directa.
3. Perder solo la respuesta, conservar el ACK y verificar una segunda lectura
   con secuencia nueva. Cambiar de BBS durante la espera y comprobar que no se
   reenvía nada al nuevo destino.
4. Perder la confirmación de POST y verificar que existe a lo sumo una copia.
   Repetir con correo y bajas. Probar NUS y el módem adicional por separado.

## Lista de la BBS revisada el 14 de diciembre de 2026

Cliente `129d9a9`. La validación entre equipos físicos sigue pendiente.

| # | Objetivo | Estado y límites |
|---|---|---|
| 1 | Sincronización | Implementada para tablones compartidos y pares autorizados, 32 entradas. Probar convergencia después de una desconexión. |
| 2 | Aparcar multimedia | Implementado. Se conserva el código, la demo y los archivos previos. |
| 3 | Capacidad dinámica | Se mide el uso real en cada alta y se calcula el límite según el volumen. Ver detalles debajo. |
| 4 | Proteger ZBBS y salas | Implementado durante 72 horas según lastmod para la expulsión automática de contactos. |
| 5 | Elegir placa y BBS al iniciar | Selección explícita en terminal, web y móvil. Cambiar BBS o :bbs. Pendiente probar BLE físico. |
| 6 | Vecinos por red | Vistas MeshCore y Meshtastic en terminal, web y móvil. Meshtastic requiere acceso administrador al repetidor. |
| 7 | Borrar publicaciones propias | El autor puede borrar sus mensajes locales y retirar los compartidos desde la BBS de origen. La retirada se sincroniza. Moderación SysOp local. |
| 8 | Más placas | BBS completa en todos los repetidores con el volumen externo habilitado. Lite opcional para mapas internos compatibles. V4 de 16 MiB queda como candidata de ampliación. |
| 9 | Descubrir BBS | NUS consulta por clave los contactos al recibir anuncios. La prueba física debe empezar con agenda vacía. |
| 10 | Chat en salas | Terminal, web y móvil por NUS sin conectar primero a una BBS. En la interfaz gráfica se actualiza la conversación con un botón. |
| 11 | Avisos en Public | Implementados para publicaciones locales no privadas. Modos excluyentes off, daily y news. Probar recepción y tiempo de aire. |
| 12 | Paridad entre clientes | Los cuatro clientes cubren selección, tablones, correo, salas y las vistas por red. El terminal conserva su consola de administración. Probar los flujos por BLE físico en cada plataforma. |
| 13 | Seguridad en nRF | Pendiente de pruebas de almacenamiento, energía, pila, actualizaciones y cambio de rol. |

### Capacidad y fijado

`mc.bbs.stats` muestra el uso del volumen, la capacidad con mensajes de
longitud máxima (`full`) y el tamaño del índice (`idx`). Cada tablón local
crece según los bytes realmente escritos. El presupuesto de reemplazo es
el 10 % del volumen menos dos bloques. En 160 KiB con bloques de 4096 bytes
quedan 8176 bytes después de la cabecera. Caben 41 mensajes de longitud máxima
o 81 con alias de 8 bytes y texto de 40 bytes. El índice permite como máximo
160 entradas en Lite y 2048 en la completa. No se reserva el archivo entero.
El correo Lite admite 32 mensajes en total. Los ficheros experimentales
anteriores no se migran. Ver ztc ADR 0038.

En cada alta local se reutilizan huecos y, al alcanzar el límite o el 90 %
del volumen, se sustituye el mensaje sin fijar más antiguo del mismo tablón.
Si están todos fijados, falla la consulta de espacio o sustituir uno solo
no libera suficientes bytes, se rechaza el alta.
El SysOp alterna el fijado con `/sys pin <tablón> <secuencia>`.
En compartidos el fijado solo ordena la vista local. La sincronización
conserva su ventana de 32 independientemente de las preferencias locales.

Con 32 publicaciones compartidas de 8 bytes de alias y 40 de texto,
los registros pasan de 6400 a 3264 bytes sin contar la cabecera. La prueba
ZTC-BBS-083 también alterna entre un tablón local y uno compartido.

### Repetidores con flash externa

La configuración normal de repetidor selecciona la BBS completa donde el
devicetree habilita `qspi_lfs`. Se instala en `/ext/bbs` y la capacidad se
calcula sobre el volumen real. La M1 conserva el mapa estándar de 680 KiB
de código. El binario combinado con Meshtastic AES-256 usa 429388 bytes de
flash y 175340 de RAM.

La matriz compila ThinkNode M1, T-Echo, T-Impulse Plus, MeshTracker X1,
SenseCAP Solar, Wio Tracker L1 y L1 1W, y XIAO nRF52840. También compila el
EVK nRF54LM20A LR2021 con SPI NOR. Todas arrancan con el servicio apagado.

Para la prueba, partir de un volumen externo preparado por Companion.
Después de flashear el repetidor, comprobar `mc.bbs.enable on` y
`mc.bbs.stats`, publicar y enviar correo, apagar y encender la placa y
verificar los datos. Desactivar y reactivar la BBS y medir el consumo en
ambos estados. Confirmar el montaje después de un arranque en frío.
