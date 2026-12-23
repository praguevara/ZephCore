# Bloqueo de RX duty dual en LR1110

T1000‑E, Companion, 2a5e760d más parche de diagnóstico, SF7 BW 62,5 CR 4/6, 869,618 MHz, D5, cambio a 35 ms. El código de diagnóstico solo se compila si se aplica el parche de banco. Las marcas de la placa son milisegundos desde arranque y las del host son UTC antes de consultar por USB. Las pruebas no miden consumo.

## Dos fenómenos distintos

En la primera serie instrumentada desde el M1 coincidieron 7/8 sondas a 35 ms y 6/8 a 39 ms. [Sondas](duty-trace.csv) y [eventos](duty-events.csv) están en el mismo orden, con una lectura inicial y dos por sonda. Las ventanas 228 y 232 contienen errores de cabecera. La 233 empezó con HEADER_VALID y terminó con RX_DONE y CRC_ERROR sin nuevo preámbulo. No hay forma de atribuir cada IRQ a una trama en un canal abierto. No hubo timeouts de BUSY. Se volvió a 35 ms y coincidieron las dos sondas de control.

El [primer bloqueo](duty-stall.csv) apareció tras unos 17 minutos de funcionamiento. La última IRQ se registró a 1 029 338 ms. Los contadores se congelaron en 753 flancos y 168 RX_DONE. Las esperas agotadas de BUSY crecieron de 0 a 29 en el CSV y a 38 al intervenir. No hubo recuperación automática. La respuesta USB más lenta registrada tardó 16 759 ms. Al desactivar y activar Meshtastic volvió la actividad y coincidieron cuatro sondas seguidas. Se interrumpió la serie prevista de tres horas para investigar. No se puede deducir de esta captura por sí sola cuál fue el primer comando fallido. Las lecturas directas no actualizan el último opcode del HAL.

## Primer fallo capturado

La segunda imagen conservó en RAM los últimos doce accesos al primer timeout de BUSY. Tras [unos 35 minutos](duty-before.csv) el monitor dejó de recibir respuesta. Al volver a consultar sin reiniciar se leyó lo siguiente.

```text
F 0 515 516 266 267 555 276 532 0 284 0 276 560 9 6 2104115 2097957 8 0 1
H 2146165 1272 2097957 8 480 278 33 15 278 15 276 8 2146164 0 0 610 35 30 1
```

En F el primer campo refleja el estado actual. Siguen doce entradas, el índice de la más antigua, el estado al fallo, el instante del timeout, el último flanco DIO1, la última IRQ, DIO1 y BUSY. El estado es op + 100 × fase + 1000 × recepción activa. La entrada cero indica una lectura directa. Rotando desde el índice 9 se obtiene la secuencia siguiente.

```text
0000 0114 0230 0203 0204 010A 010B 022B 0114 0214 0000 011C
```

Tras RX_DONE (8) se rearmó SetRxDutyCycle (0x0214). Siguieron una lectura directa y SetStandby (0x011C). Al vencer la espera del HAL, BUSY estaba alto, DIO1 bajo y la operación seguía en RX duty (6), sin cambio de sync pendiente. Al consultar después, la operación era NONE (0). El detector de bloqueo existente solo actúa en RX. El código original de lr11xx_rssi_begin descartaba el resultado de SetStandby y SetRx. Si falla el rearme posterior, lora_radio_rx_restart aborta y deja de escuchar. La captura identifica el límite de la operación fallida, sin resolver el instante eléctrico de NSS respecto al reloj interno del chip. No prueba que el primer incidente histórico tuviese la misma causa.

## Reproducción acelerada

Una petición de banco llama al propio lr11xx_get_rssi_burst con ocho lecturas separadas por 32 µs. Se espacian las peticiones entre 40 y 105 ms para muestrear diferentes fases del ciclo. El ensayo fuerza muchas más interrupciones de RX que el uso normal. La tasa por intento no equivale a una tasa por hora.

- [Secuencia original](duty-stress-original.csv). El intento 47 reprodujo BUSY alto en 0x011C tras lectura directa. La imagen de comparación ya gestionaba el error llamando a la recuperación existente. Volvió a RX duty.
- [Despertar con pulso NSS](duty-stress-wakeup.csv). Incluso sin la lectura directa previa y con protección de preámbulo por software, el intento 421 registró otro timeout de 0x011C. El contador de fallos es acumulado y pasó de 1 a 2. Se descartó esta variante como solución preventiva.
- [Veto por GPIO BUSY](duty-stress-busy.csv). Se evitó también el pulso NSS y se comprobó el pin antes de emitir SetStandby. El intento 157 volvió a fallar en 0x011C. El valor del pin en un instante no garantiza que el chip siga en la misma fase al emitir el comando.
- [Ventana inicial](duty-stress-window.csv). El driver limita el acceso a la primera mitad de la escucha iniciada por el host. No extrapola los ciclos autónomos. Con 1 a 12 ms entre intentos no hubo nuevos fallos, pero solo se completaron 6 de 4000 peticiones. El contador de fallos ya estaba a 1 al empezar.
- [Mantenimiento periódico](duty-scheduled.csv). En Companion se aplazaron 85 peticiones sin completar ninguna ráfaga. El evento de RX despierta el bucle principal, pero el mantenimiento solo se ejecuta en HOUSEKEEPING. Se interrumpió la serie y se añadió la entrega de la petición pendiente desde recvRaw en el hilo principal.

## Muestreo de la candidata de laboratorio

En modo 3 se registra el tick anterior a SetRxDutyCycle. Una medición de ruido solo puede interrumpir el ciclo en la primera mitad de la primera ventana de escucha (unos 22,75 ms en esta prueba). Es un margen experimental. Se respeta BUSY y el preámbulo o la cabecera en curso mediante DIO1 y las marcas de tiempo del driver. Así se elimina la lectura directa previa a SetStandby para esta ruta. Si se perdió la ventana, el adaptador guarda el número de secuencia de RX. Un nuevo fin de recepción permite atender la medición pendiente al procesar RX en el hilo principal. La confirmación del estimador y la prueba CAD siguen dependiendo de la frescura de la muestra. Con muy poco tráfico se pueden espaciar las muestras. El contador bursts mide ráfagas completas, no actualizaciones aceptadas por el estimador.

La imagen de banco trata los fallos de SetStandby y SetRx del muestreo llamando a lr11xx_recover bajo el bloqueo del driver. Esto permitió continuar el ensayo de estrés al fallar, pero para pasar una prueba de estabilidad se exigen cero recuperaciones. Antes de promoverlo a producción hay que acotar la recuperación al fallo de hardware identificado, verificar el coste en energía y la sensibilidad y revisar la latencia de procesamiento de paquetes. No se ha ensayado este mecanismo en LR20xx.

## Repetición

Usar [el procedimiento del banco](README.md) con receiver-stability.patch en lugar de receiver.patch sobre 2a5e760d. Son parches independientes. El firmware de la T1000‑E incluye comandos de laboratorio y queda por defecto en modo 3 a 35 ms. El M1 requiere la imagen de TX para las sondas. El monitor solo lee contadores en RAM. No consulta registros de radio. No abrir otra consola USB en paralelo.

```sh
python3 monitor.py "$RX" --seconds 60 --period 10
python3 endurance.py "$RX" --seconds 10800 > ambient.csv
python3 endurance.py "$RX" --send "$TX" --probes probes.csv > endurance.csv
```

El tercer comando emite cuatro sondas MTTM al principio y cada media hora, incluida la última tanda al final de las tres horas. Cada tanda tiene su propia cabecera CSV. No se debe mezclar esta serie con el estrés acelerado. El comando hist devuelve los campos de monitor.py, con los contadores acumulados desde arranque. switch_age mide el tiempo desde el último flanco DIO1, que puede haber cambiado desde el preámbulo. Un fallo detiene la prueba para preservar first. El comando floors devuelve aplazamientos, ráfagas completadas y modo. El comando sample fuerza una petición. Los modos safe 0, 1 y 2 sirven solo para reproducir los controles de laboratorio.

## Segundo bloqueo, durante el cambio de sync

Con el muestreo diferido atendido desde recvRaw, la [serie de 49 minutos](duty-sync-stall.csv) completó 105 ráfagas y aplazó 176. Coincidieron [6/8 sondas](duty-sync-stall-probes.csv) y se observaron 542 RX_DONE en el canal, incluidos errores de CRC. El primer fallo apareció con el siguiente registro.

```text
F 0 0 276 555 0 276 555 0 276 555 0 276 555 3 106 2937952 2934916 16 0 1
```

Los doce accesos fueron cuatro secuencias de lectura directa, ClearIrq (0x0114) y SetLoRaSyncWord (0x022B), sin rearme entre ellas. La última IRQ fue PREAMBLE_DETECTED (16). El primer timeout se registró 3036 ms después de ese flanco. La operación al fallo era 106 (RX duty en fase WAIT) y al consultar era 0. Es coherente con la escritura a 35 ms y la espera de BUSY del HAL de 3000 ms. El error devuelto por la escritura lleva a lora_radio_op_abort en la versión inicial. El mecanismo de recuperación periódica deja de ser aplicable cuando la operación termina. Esto distingue el parón de la pérdida de un solo paquete.

Después de reactivar Meshtastic hubo además otro timeout en 0x011C y 181 rearmes entre 3 009 099 y 3 058 426 ms sin nuevos flancos DIO1. El código de lr11xx_wake puede reiniciar el chip sin restaurar los parámetros del módem cuando se reclama RX para otra operación. No se instrumentó ese reinicio en esta versión y la causa de los rearmes queda sin confirmar. Una segunda reconfiguración recuperó DIO1.

La variante siguiente comprueba la cabecera en curso, DIO1 y BUSY antes de la escritura temporizada en RX duty. Si la escritura falla y el HAL registró un timeout de BUSY durante esa llamada, usa la recuperación del driver bajo su propio bloqueo. También restaura la configuración RX al salir del reset de wake durante una recepción. El comando guard informa de omisiones por cabecera o DIO1, omisiones por BUSY, recuperaciones durante el cambio y preámbulos repetidos. Es instrumentación de banco.

## Tercer bloqueo, en la IRQ

La [serie con comprobación previa](duty-guard.csv) duró unos 94 minutos. Se completaron 208 ráfagas y coincidieron [12/16 sondas](duty-guard-probes.csv), 8/8 M y 4/8 T. Las cuatro pérdidas T se concentraron en las dos primeras tandas. En las dos últimas llegaron todas. Al detener la serie, guard dio 40 omisiones por cabecera o DIO1, tres por BUSY, cero recuperaciones en la escritura y 498 preámbulos repetidos.

```text
F 6 0 276 555 0 276 0 276 276 267 555 276 532 7 106 5671118 5668118 16 1 1
```

El último acceso fue ClearIrq (0x0114), precedido por una lectura directa. La espera venció a los 3000 ms del flanco, con DIO1 y BUSY altos. La IRQ anterior era de preámbulo. El controlador acabó procesando HEADER_ERROR y la operación pasó de 6 a 0. El primer fallo precedió a la escritura diferida. Proteger solo la escritura no cubre los accesos del propio manejador de IRQ. Se reactivó Meshtastic para recuperar RX.

## Resultado de la prueba de tres horas

La última versión de [receiver-stability.patch](receiver-stability.patch) combina las protecciones anteriores con una transición en el primer preámbulo. Solo se ha ensayado en la T1000‑E del banco con el perfil indicado arriba. Se aplicó sobre los fuentes de radio de 2a5e760d. El paquete DFU ensayado tiene SHA-256 `e3e6ea371bb34b38a9d983a6f466c7bb91f7199649443ea408c1d212c824044c`. La instrumentación es para un único receptor, no se distribuye con el firmware normal.

1. En reposo se arma SetRxDutyCycle con 45 502 µs de escucha, 3235 µs de sueño y sync 0x2B. El indicador bank registra el último rearme. No distingue las fases internas posteriores.
2. En la primera IRQ de preámbulo sin cabecera ni fin de paquete se pasa a STDBY_XOSC, se limpia la IRQ y se inicia SetRx con límite de 2 × RX + sueño (94 239 µs, redondeados hacia arriba a pasos RTC). Es el mismo presupuesto de adquisición que contempla el SDK para la extensión de escucha. Esta vez lo controla una recepción individual sin vuelta autónoma al sueño. No se toca el formato en el aire.
3. Se programa un solo cambio de sync a 0x12 a 35 ms de la atención del primer preámbulo. Las nuevas detecciones durante esta adquisición no programan otro cambio. Si la cabecera ya es válida, DIO1 tiene otra interrupción pendiente o BUSY está alto, se omite la escritura. Al finalizar el paquete o vencer la adquisición se vuelve a armar el ciclo. Los timeouts normales de adquisición se cuentan aparte de los fallos del bus.
4. Si el HAL agota BUSY dentro del procesamiento de la IRQ, se intenta la recuperación existente bajo el bloqueo del driver. El monitor considera cualquier intervención un fallo, aunque la radio vuelva a recibir. No hubo que ejercer esa ruta durante la serie final.

| Ensayo | MeshCore | Meshtastic | Total |
|---|---:|---:|---:|
| [Comprobación inicial](duty-acquisition.csv) | 4/4 | 4/4 | 8/8 |
| [Siete tandas de cuatro a +22 dBm](duty-endurance-probes.csv) | 13/14 | 14/14 | 27/28 |
| [Control posterior a −9 dBm](duty-endurance-low.csv) | 8/8 | 8/8 | 16/16 |
| Total con la misma imagen | 25/26 | 26/26 | 51/52 |

El [registro del monitor](duty-endurance.csv) va de 01:17:00 a 04:17:04 UTC del 20 de diciembre de 2026. La última consulta del CSV precede a la séptima tanda. La siguiente lectura manual, tras esa tanda, dio estos valores.

```text
hist H 10869328 8071 10868486 256 3991 1579 85 468 1579 0 0 0 0 0 0 2834 27 296 0
acq A 2116
guard G 11 0 0 1875
floors R 652 366 3
bank RX 2 45502 3235 18 93 35 2103
```

Durante la serie no se agotó BUSY, no falló ninguna lectura de IRQ y no se registraron recuperaciones. La primera sonda M193 no coincidió. Las 27 siguientes sí. Los 1579 RX_DONE son acumulados desde el arranque e incluyen tráfico ambiental y tramas con CRC incorrecto. No son un recuento de paquetes válidos. El contador acq registra entradas a recepción individual. El contador timeout de hist incluye también expiraciones que la capa común clasifica aparte, por ejemplo CAD_RX.

Esta prueba acota la estabilidad observada. No aísla el efecto de cada cambio ni permite atribuir todas las pérdidas anteriores a una sola causa. Faltan medidas de consumo, sensibilidad y comportamiento con preámbulos que llegan al final de la ventana. Volver a adquirir el preámbulo puede perjudicar especialmente a los de 16 símbolos. El ensayo no valida otros SF, otros anchos de banda ni LR20xx.

El M1 volvió a +22 dBm después del control. Reducir la potencia sin atenuación calibrada no simula una recepción al límite de sensibilidad. Al terminar, bank registraba 51 coincidencias y el contador de fallos de BUSY seguía en cero.

## Silencio tras preámbulo con D5 y recuperación tras TX local

El 21 de diciembre de 2026 el historial de MeshCore saltó de las 16:28 a un envío local a las 21:07 CET. El otro nodo mostró tráfico intermedio y recibió el envío directo. El usuario también observó silencio de Meshtastic. No hay traza continua de esas horas. La última transmisión guardada antes del ensayo (64) tuvo siete ecos registrados y siete pushes.

A las 00:07 CET del 22 se observó otro silencio en la T1000-E de laboratorio con los parches de estabilidad y TX sobre 02531022. Uptime 114233211 ms, último flanco 113699540 ms, IRQ 16 (PREAMBLE_DETECTED), operación lógica 6, último modo programado 2. USB respondía en milisegundos. La captura inicial ya tenía dos fallos BUSY, una recuperación y un fallo de lectura. La última marca de fallo BUSY era 18062082 ms desde arranque, muy anterior al silencio.

[Resultados de las sondas](duty-field.csv) y [contadores](duty-field-irq.csv). Cada bloque tiene una lectura inicial y dos por sonda. El M1 confirmó TX de cada patrón. Antes del envío local fallaron dos bloques MTTM enteros sin variar los 204050 flancos, 60564 armados, 40434 RX_DONE ni los contadores de error. El último preámbulo llevaba más de diez minutos sin otro flanco.

Se adaptó test_channel_echo_hil.py en modo pasivo para un único envío privado por el slot 12 verificado libre, sin cambiar potencia ni reiniciar. Se retiró el canal temporal. Tras preparar el canal y antes del envío seguían los mismos contadores. El M1 recibió el original. La T1000-E registró un eco y un push.

```text
H 114319430 204050 113699540 16 105947 40434 3442 10204 40434 2 284 8 18062082 0 1 60564 36 7127 1
T 65 114320832 114320833 114320901 18 114320908 114321147 114321153 0 1 114321470 1 114321470
H 114326927 204061 114321589 1024 105952 40435 3442 10205 40435 2 284 8 18062082 0 1 60569 27 7127 1
```

Rearme 6 ms después de TX_DONE y 4/4 sondas posteriores. El fallo observado está por debajo de la entrega a la app. No se conoce el modo físico durante el silencio. Para separar una IRQ terminal perdida de un comando rechazado, registrar en la siguiente imagen el estado de adquisición, la máscara leída y borrada, DIO1, BUSY y estado del comando al entrar y salir de RX individual. Revisar la carrera entre leer IRQ y borrar todas al repetirse un preámbulo. No hay prueba todavía de esa carrera.

El ensayo endurance.py admite hasta 172800 s (48 h). Con --send se detiene si falla el bloque completo, captura hist y first y distingue si hubo flancos. La falta de tráfico ambiental por sí sola no determina fallo. El control de errores acumulados sigue activo, por lo que para una placa que ya registró BUSY se debe conservar la evidencia primero y usar probe.py para el diagnóstico puntual.

## Ensayo de pérdida de IRQ entre lectura y borrado

Base 80813f2d. Aplicar receiver-stability.patch, tx-trace.patch e irq-race.patch en ese orden. Solo en banco, con el transmisor de diagnóstico. El modo old puede dejar al receptor en standby. Conservar hist, first, bank y race antes de rearmar con mt.enable off y mt.enable on. Comprobar que vuelve al modo 2. El comando race fix cancela la inyección y selecciona la máscara parcial hasta reiniciar, sin rearmar el receptor.

```sh
python3 irq_race.py "$RX" "$TX" --inject old --send
# Tras documentar el fallo y rearmar
python3 irq_race.py "$RX" "$TX" --inject new --send
```

El ensayo espera 130 ms una vez tras leer un segundo preámbulo en RX individual. No usar la entrega del paquete interrumpido como criterio. La fila X da inyección pendiente, máscara parcial activa, IRQ original, ms, resultado GetStatus, IRQ pendientes, modo, estado del comando, DIO1, BUSY, máscara de borrado, resultado GetStatus posterior, IRQ restantes, modo posterior, DIO1 posterior e inyecciones completadas. Si el contador no avanza no se ha ejecutado la prueba.

En [la primera inyección](irq-old.txt), al leer 0x10 apareció 0x400450 antes del borrado (CMD_ERROR, TIMEOUT, HEADER_ERROR y preámbulo). El LR1110 ya estaba en STBY_RC. Tras borrar todo quedó IRQ=0, DIO1=0 y se perdieron ambas sondas posteriores. El mecanismo reproduce el silencio, sin demostrar la secuencia exacta de la tarde anterior. La primera imagen disparaba solo con 0x10. La segunda admite también el bit incidental CMD_ERROR. El borrado parcial de laboratorio permite observar ese bit. El driver dispone de lr11xx_zc_irq_clear para incluirlo siempre en la máscara.

## Comparación física del 22 de diciembre de 2026

[Ocho inyecciones consecutivas](irq-ab.csv) en la misma T1000-E y el mismo arranque de la segunda imagen, con el M1 en 869,618 MHz, SF7, BW 62,5 kHz y CR 4/6. Se anotan los segundos Unix del host al inicio de cada prueba y los ms de placa al inyectar. No contar la trama interrumpida. Cuatro inyecciones solo encontraron cabecera válida (0x400030) y el transceptor seguía en RX. Son filas sin post_matches, excluidas de la comparación por irq_race.py.

| Evento terminal durante la pausa | Máscara | IRQ después | DIO1 | Sondas T, M posteriores |
| --- | --- | --- | --- | --- |
| Borrado global, una vez | 0xBFFCFFC | 0 | 0 | 0/2 |
| Borrado selectivo, tres veces | 0x400010 | 0x440 | 1 | 6/6 |

En los cuatro casos válidos, el LR1110 ya estaba en STBY_RC y 0x400450 estaba pendiente antes del borrado. Con la máscara parcial sobrevivieron HEADER_ERROR y TIMEOUT. Con la global se detuvieron los flancos en 62 y el último evento lógico fue 16. Se restauró la escucha con mt.enable off y mt.enable on tras documentar ese control. El resultado demuestra la carrera forzada. No existe registro de IRQ en el instante exacto del incidente original.

### Candidata sin instrumentación

Companion dual d7633c14, SHA-256 del UF2 92ff70f266596c9143ca4459739848a78d396e18974ecc7d7dc98f17db5ea06a. Al arrancar se comprobó rxduty=1 y mt.enable=on. Se usaron dos canales privados temporales por equipo, retirados y verificados al terminar. Orden MTTMMTTM. Los cuatro textos MeshCore directos coincidieron en MAC, contenido y marca temporal. Hubo aviso 0x83 y aumento de mt.stats heard en las cuatro ventanas Meshtastic (incrementos 1, 1, 1, 3). La última cifra muestra tráfico concurrente. Esta prueba no lee la cola del usuario y no identifica cada texto MT de forma inequívoca.

Para [comprobar la actividad](candidate-smoke.csv) sin comandos de laboratorio en el receptor, usar pyserial y el M1 de transmitter.patch. El modo sin --send solo consulta contadores. El puerto USB del receptor queda ocupado. No cambiar el perfil durante la prueba.

```sh
python3 -m unittest test_candidate_soak test_irq_race test_endurance
python3 candidate_soak.py "$RX" --send "$TX" --seconds 86400 > candidate-day.csv
```

El M1 confirma TX de cuatro patrones ZLRA cada media hora. Su forma no corresponde a un texto válido. Con el perfil dual, MtRelayPort::onFrame suma cada patrón recibido a dropped cuando unopened devuelve RX_IGNORED. La señal buscada es el aumento de dropped tras cada emisión y el progreso de recv. No es pérdida RF ni una coincidencia por ID. Otros paquetes descartados podrían enmascarar un fallo. El script registra los deltas y detiene el ensayo ante regresión de contadores o una tanda sin progreso de dropped. Confirmar por separado los silencios, los envíos locales que podrían recuperar RX y los huecos USB. Los reinicios de ciclo por timeout (restarts) son independientes del uptime del equipo.

### Comparación simultánea de dos receptores

Para distinguir copias de mensajes se necesitan dos Companion en el mismo perfil, T1000-E y ThinkNode M1. Reservar ambos puertos sin otro lector USB. Usar Python con pyserial y pytest, desde la raíz. El primer comando solo escucha y pide estadísticas. No manda tráfico por radio, no extrae la cola del móvil y no cambia canales. Alternar con las sondas activas en ventanas separadas.

```sh
python tests/meshbench/lr_pair_capture.py "$RX" "$TX" 605 > /tmp/paired.jsonl
python tests/meshbench/lr_pair_report.py /tmp/paired.jsonl
python -m pytest -q tests/meshbench/test_lr_pair.py
```

- El registro guarda huellas de 64 bits, metadatos de recepción y contadores. El último salto flood se seudonimiza por sesión. Mantener el JSONL local. Las huellas se pueden relacionar con tráfico público.
- El informe compara el intervalo común entre muestras completas. Empareja una sola vez cada trama con los mismos bytes y un margen de 250 ms según el reloj USB del host. La latencia USB no mide el tiempo en el aire. Un registro tardío puede quedar sin pareja. Revisar los extremos y el desfase antes de atribuir una ausencia a RF.
- Para texto de grupo (tipo 5), la huella de tipo y carga sin ruta agrupa copias por distintos caminos. No autentica el mensaje ni confirma entrega a la aplicación. Para otros tipos solo compara cargas. `only` cuenta copias sin pareja y `exclusive_group_text` cuenta cargas de texto ausentes por completo del otro registro.
- Contrastar `logged` con los incrementos de `flood_rx + direct_rx`. Si `mc_gap` difiere de cero, investigar primero cobertura del USB, límites temporales y descartes de parseo. Dispatcher::checkRecv emite 0x88 antes del parseo de MeshCore y después del filtro de tramas ajenas. También existen ecos sintéticos de textos MT propios. Separar los intervalos con TX local.
- `heard` y `dropped` son contadores de MtRelayPort. No hay identificadores de todo el tráfico MT en 0x88. `recv_errors` incluye errores de radio y desbordamiento de la cola RX. `peer_interval_*` resume el intervalo de muestreo del otro receptor, no el estado de una trama concreta. Se necesitan IRQ con marcas temporales para separar colisión, cabecera, ventana de sueño y desbordamiento.

#### Primer corte pasivo, 22 de diciembre de 2026

De 12:09:44 a 12:19:48 CET, mismo arranque, sin TX de ninguno de los dos. En esta primera versión el reloj de muestreo se desplazaba ligeramente en cada ciclo. Para cerrar los contadores del M1 se usó la primera lectura del monitor a las 12:19:50, anterior a las sondas y unos 2,3 s posterior a la última lectura de la T1000-E. El capturador actual usa plazos absolutos compartidos.

| Incremento | T1000-E | M1 |
| --- | ---: | ---: |
| recv | 54 | 61 |
| flood_rx / 0x88 | 23 / 23 | 23 / 23 |
| direct_rx | 0 | 0 |
| heard | 7 | 10 |
| dropped | 24 | 28 |
| recv_errors | 5 | 2 |

Las 23 huellas completas coincidieron una a una, 18 de tipo 5. Desfase absoluto mediano de 5,51 ms. Mediana de la diferencia de RSSI reportado T1000-E menos M1 de +15 dB. No se calibraron los receptores. En los minutos sexto y séptimo la diferencia conjunta fue de cinco recepciones (dos heard y tres dropped), con cuatro errores de la T1000-E y ninguno del M1. La asociación temporal no permite asignar un error a una trama. En esos minutos los flood fueron 2 y 2 en total. No se identifica una pérdida de texto de grupo en esta muestra. No hay huellas de la franja anterior ni un registro por trama de Meshtastic.

## Error de bus durante la recepción (23 de diciembre de 2026)

Desde d177ef9e, un fallo al leer o borrar la IRQ durante RX abortaba la recepción y borraba el callback, sin que el adaptador se enterase. Se forzó ese fallo en la T1000-E con [un parche solo de laboratorio](bus-error/lab-inject.patch) sobre bf8866ad. La imagen «viejo» usa el driver de 119c389d y la misma inyección. Modo 1, falla la lectura. Modo 2, falla el borrado. La M1 emitió cuatro sondas MTTM tras cada fallo, sin TX local de la T1000-E. Cada sonda se validó byte a byte. [Datos](bus-error/C-inyeccion.csv), [guion](bus-error/inject.py).

| Driver | RX | Modo | Inyecciones | Estado después | Sondas recibidas |
|---|---|---|---:|---|---:|
| viejo | dual | 1 y 2 | 3 + 3 | NONE, sin callback | 0/24 |
| viejo | continua | 1 y 2 | 3 + 3 | NONE, sin callback | 0/24 |
| nuevo | dual | 1 y 2 | 5 + 5 | RX duty, con callback | 40/40 |
| nuevo | continua | 1 y 2 | 5 + 5 | RX, con callback | 40/40 |

En otra repetición el driver viejo siguió sordo unos cinco minutos hasta un advert propio, y entonces recibió 2/2. Cuadra con los silencios observados que terminaban al enviar, sin demostrar que tuvieran esta causa. En modo 2 con ciclo dual el driver nuevo reinicia el chip, y en 3 de 5 casos se perdió la trama en curso.

La candidata limpia recibió en 12/12 ventanas en dual y 12/12 en continua, medido por contadores. Con la M1 emitiendo, salieron y se oyeron 6/6 adverts propios en cada modo, en 0,60 a 1,07 s. Un [seguimiento de 30 minutos](bus-error/D-soak.csv) terminó sin error. En el bloque final se perdió una de cuatro sondas, de causa no determinada.

No se probaron timeouts reales de BUSY, fallos de la escritura diferida, la sonda CAD, LR2021 ni la puerta de TX frente al driver viejo.
