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

## Candidata de laboratorio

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
