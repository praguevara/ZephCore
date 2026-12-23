# Envío MeshCore y retorno de las repeticiones

Ensayo del 20 de diciembre de 2026 sobre `6305f8dc`, con la corrección LR11xx y los dos parches de banco indicados abajo. Companion dual, T1000‑E LR1110 y ThinkNode M1 SX1262, 869,618 MHz, SF7, BW 62,5 kHz, CR 4/6, preámbulo MeshCore de 32 símbolos. La T1000‑E usa la adquisición experimental D5 a 35 ms. El M1 usa el firmware de banco descrito en [README](README.md).

## Qué significa cada señal

El comando de texto de canal 0x03 recibe OK al entrar en cola. El dispatcher pasa por la escucha previa y el driver. TX_DONE indica que la radio terminó la transmisión local. En recepción, Dispatcher::checkRecv entrega las tramas MeshCore a logRxRaw antes del filtrado de duplicados. Companion envía 0x88 con la trama. El retorno con el mismo contenido y una ruta ampliada permite contar repeticiones. Ninguna de esas señales prueba que un destinatario concreto haya leído el mensaje.

La tarea diferida de sync toma el mutex y comprueba la operación antes de escribir. ZTC-LRTX-002 ejecuta los dos vencimientos pendientes después de que TX reclame la radio. La variante de laboratorio admite también RX duty, y excluye TX. El chip puede perder una trama sin quedar bloqueado.

## Defecto corregido

El código anterior descartaba los errores del SDK al preparar el módem, la longitud, el búfer y las IRQ. Al simular un fallo de escritura de la syncword con 0x2B previo, se ejecutaba SetTx y se devolvía éxito. Al fallar el búfer, el mismo ensayo conservó el byte anterior 0x55 en vez del nuevo 0xAA. Con el cambio, se propaga -EIO, se rehabilita DIO1 y se impide lanzar un envío preparado a medias. El camino de error existente del dispatcher gestiona la negativa. Sin nueva política de reenvío. El SDK de estas escrituras informa del transporte SPI y BUSY. No prueba la aceptación interna de cada comando.

MeshCore `companion-v1.17.1-2-g0679dbef`, `src/helpers/radiolib/RadioLibWrappers.cpp`, RadioLibWrapper::startSendRaw, solo pasa al estado de espera si startTransmit devuelve éxito. Aquí la configuración previa pertenece al driver nativo. ZTC-LRTX-001 extrae el código C e inyecta por separado los diez fallos de preparación y el de SetTx. Compilado para T1000‑E Companion dual (444356 B flash, 233320 B RAM, +80/+0 frente a la medición anterior), Companion estándar y repetidor dual, RAK4631 repetidor y Companion dual, y ThinkNode M1 Companion dual. En hardware se ejecutó el candidato instrumentado en T1000‑E. El M1 conservó su imagen previa.

## Evidencia del banco

Antes de instrumentar, la imagen D5 anterior registró seis envíos y el M1 comprobó cinco textos. Volvieron las cinco copias controladas. Muestra demasiado pequeña para comparar porcentajes. [Registro anonimizado de los 44 intentos instrumentados](tx-echo.jsonl), con observaciones parciales y fallos incluidos.

| Intentos | Modo | Original comprobado en M1 | Al menos un retorno notificado por T1000‑E |
|---|---|---:|---:|
| 1–25 | M1 añade su salto por 0x41 si recibe el original | 23/25 | 23/25 |
| 26–44 | M1 observa la red sin repetir desde el script | 18/19 | 16/19 |

Los 44 dieron TX_DONE. El primer SetRxDutyCycle satisfactorio llegó 6–14 ms después. Todas las copias coincidentes registradas tuvieron una escritura Companion aceptada. El firmware indicó cero fallos BUSY y cero recuperaciones. La medida usa USB, sin verificar la interfaz gráfica, la entrega BLE ni los observadores web.

- 13, 17 y 43 sin original comprobado en M1. En 17 y 43 subió recv_errors, que agrega CRC, cabecera y desbordamiento de cola, también de tráfico ajeno. El 18 repitió el texto del 17 con marca temporal nueva y volvió por dos rutas.
- 30 y 42 con original comprobado en M1 y sin retorno observado en T1000‑E. El 31 repitió el texto del 30 y volvió. En 42 ambos nodos escucharon cuatro segundos sin identificar una repetición. El reenvío 43 tampoco tuvo éxito.
- 26 muestra el límite del observador inicial de dos segundos. El registro local sí captó el eco 2348 ms después de TX_DONE. La prueba actual escucha cuatro segundos. El 12 tuvo retorno por otra ruta sin confirmar la copia exacta del M1.
- 32–39 con retorno común en los ocho casos. En 40, ambos recibieron el primer salto y solo el M1 registró otro de tres saltos a −109 dBm y SNR −9 dB. La recepción de una copia adicional depende de la radio y de la ubicación. No se asigna una causa única a estas diferencias.

Estas pruebas reproducen la ausencia de repeticiones aun tras una transmisión correcta. No hay evidencia de un fallo de preparación en los intentos registrados. No se añade reenvío automático al producto.

## Reproducción

- Host con `python3 tests/run.py run`. Para MeshBench, preparar las imágenes RAK4631 según [MESHBENCH.md](../MESHBENCH.md) y ejecutar `python -m pytest -q 'tests/meshbench/test_relay.py::test_relay[channel_echo]'`. Alice y Bob solo se alcanzan por Relay. Con repetición desactivada, Relay recibe el original. Tras activarla se reenvía el mismo texto y se comprueba la ruta con los identificadores de mensaje y paquete, el texto en destino y un nuevo marco 136 en origen en ambas direcciones. Dos ejecuciones completas satisfactorias. El modelo SX1262 no reproduce el silicio LR1110.
- En un árbol de laboratorio limpio, aplicar primero `git apply docs/zephtacore/lr-rx/receiver-stability.patch` y luego `git apply docs/zephtacore/lr-rx/tx-trace.patch`. Compilar T1000‑E Companion dual como en el README. Son parches exclusivos de banco. El ensayo requiere dos puertos libres, la configuración anterior, canal 8 vacío en la T1000‑E, ambos equipos a +22 dBm y una red de pruebas autorizada. El script instala una clave aleatoria temporal solo en la T1000‑E, baja a −9 dBm los transmisores de prueba y restaura los ajustes al salir. No consume la cola de mensajes. En modo activo inicia sesión Companion en el M1. La red puede repetir las tramas privadas.
- Usar pytest, pyserial y cryptography. Con el entorno de la suite y los puertos reales, ejecutar el comando siguiente. Para observar sin repetir desde M1, añadir `ZTC_ECHO_PASSIVE=1`. El test falla si un intento pierde su retorno, aunque se recupere al reenviar el texto una vez en la siguiente posición. El número de posiciones incluye los reenvíos.

```sh
ZTC_HIL_ECHO=1 ZTC_HIL_PORT_A=/dev/cu.usbmodem212201 ZTC_HIL_PORT_B=/dev/cu.usbmodem21101 \
  ZTC_ECHO_COUNT=3 python -m pytest -sq tests/meshbench/test_channel_echo_hil.py
```

La consola USB de texto `txdiag` devuelve T y 13 enteros. Son el contador de comandos de canal MeshCore, instante de comando, aceptación en cola, inicio de preparación, syncword decimal, SetTx (negativo si falla), IRQ TX_DONE, primer rearme duty, reservado, cantidad de ecos, instante del último, cantidad de escrituras Companion aceptadas e instante de la última. Tiempos en ms desde el arranque. La captura sigue el último texto de grupo sin ámbito con ruta vacía y compara los bytes tras la ruta. Consultar antes de otro envío. En tráfico simultáneo, las marcas de comando y radio pueden corresponder a envíos distintos.

En JSONL, peer confirma el contenido original mediante MAC, tiempo y texto. echo refleja la ventana del host. trace es txdiag. delta contiene variaciones de contadores del M1. paths en echo-paths son tres cantidades (T1000‑E, M1, comunes). En echo-rssi hay dos listas en ese mismo orden de nodos, con saltos, RSSI, SNR y coincidencia en el otro receptor. Los resultados sin original comprobado carecen de comparación de rutas.

## Eco en la candidata limpia, 22 de diciembre de 2026

Companion dual T1000-E d7633c14, M1 de laboratorio, SF7 / BW 62,5 / CR 4/6, 869,618 MHz, +22 dBm. No se reinició la T1000-E. El monitor de larga duración se pausó para usar ambos puertos en exclusiva.

En el minuto del incidente local, sent subió de 5 a 7 y recv de 2051 a 2052. La única entrada adicional coincidió con un incremento de dropped. Entre las muestras de las 09:11:11 y 09:16:12 UTC también subió heard de 662 a 665. flood_rx permanecía en 397 al consultar por USB, el mismo valor que a las 08:51 UTC. Las 19 observaciones del primer mensaje en el analizador compartían el primer salto. No permiten saber cuántas repeticiones eran audibles al lado del emisor. El segundo texto no apareció en el listado Public consultado.

Antes de emitir desde la T1000-E hubo progreso en las cuatro ventanas MTTM de sondas y se verificaron cuatro textos MeshCore directos del M1 por MAC, hora y contenido. Dos ventanas de texto MT dieron aviso y aumento de heard. Después se midió cada envío independiente en un canal temporal, sin cambiar potencia. El par captura tramas crudas sin necesidad de instalar la clave en él.

| Serie | Emisor | Directos en el par | Eco en el emisor | Copias con saltos en el par |
| --- | --- | --- | --- | --- |
| 1 | T1000-E | 4/4 | 0/4 | 0/4 |
| 2 | T1000-E, M1 repite de forma controlada | 4/4 | 4/4 | 0/4 |
| 3 | T1000-E | 4/4 | 0/4 | 0/4 |
| 4 | M1 | 4/4 | 0/4 | 0/4 |

[Capturas sin identificadores](field-echo.jsonl). En la serie 3 un paquete tuvo 21 observaciones externas y los otros tres no figuraban en la consulta por hash. En la serie 4 los cuatro tuvieron solo una observación directa cada uno. No asumir independencia del observador local. Las series 1, 3 y 4 fallan deliberadamente la aserción de eco. La serie 2 demuestra recepción inmediata de una copia fuerte, a −41 dBm. No reproduce la sensibilidad ante señales débiles. No permite atribuir los fallos a BLE, a un repetidor concreto ni al cambio de sync.

```sh
ZTC_HIL_FIELD=1 ZTC_FIELD_SLOT=12 ZTC_ECHO_COUNT=4 \
  ZTC_HIL_PORT_A=/dev/cu.usbmodem212201 ZTC_HIL_PORT_B=/dev/cu.usbmodem21101 \
  python -m pytest -sq tests/meshbench/test_channel_echo_hil.py::test_field_echo
```

Usar solo con banco autorizado. El slot del emisor debe estar libre. ZTC_FIELD_REVERSE=1 intercambia los roles. ZTC_FIELD_REPEAT=1 hace que el par repita el original autenticado. Cada captura dentro de local o peer indica saltos, RSSI, milisegundos desde el comando y, en la salida de consola, hash de paquete para comparar con el analizador. delta informa sent, recv y recv_errors del emisor y del par. La ventana es de seis segundos. El registro USB de la trama no acredita que el cliente BLE la mostrara.

En 90 s de escucha simultánea inmediatamente después, ambos equipos registraron tres recepciones, una entrada heard, dos dropped y ningún flood_rx nuevo. El M1 sumó un error de recepción y la T1000-E ninguno. No se midió la sensibilidad ni se controló la propagación. La falta de ecos también en SX1262 hace insuficiente atribuir el incidente al LR1110.

Desde esta prueba candidate_soak.py incluye flood_rx, direct_rx y flood_tx. Con --send también consulta al M1 antes de cada muestra periódica y añade campos peer_ (vacíos en las submuestras de la tanda activa). Para analizar el CSV, usar los nombres de las columnas. Los contadores son acumulados desde el arranque de cada equipo y las consultas se separan unos milisegundos.

### Tras reconectar el repetidor local

Misma imagen, sin reinicio, sin cambios de potencia y sin forzar repeticiones en el M1. El usuario informó de que el repetidor de enlace se había quedado sin batería. Entre 09:42:24 y 09:43:25 UTC flood_rx avanzó de 409 a 411 en la T1000-E y de 17232 a 17234 en el M1, antes de las nuevas pruebas.

| Serie | Emisor | Directos en el par | Eco en el emisor | Copias con saltos en el par |
| --- | --- | --- | --- | --- |
| 5 | T1000-E | 4/4 | 2/4 | 2/4 |
| 6 | M1 | 4/4 | 4/4 | 4/4 |
| 7 | T1000-E | 4/4 | 4/4 | 4/4 |

En las series 6 y 7 se añadió el primer salto a cada captura después del hash (en el JSONL sin hash ocupa la cuarta posición). Las ocho copias recibidas por ambos equipos pasaron por 2882 en un salto. En la serie 5 los dos intentos sin eco tampoco constaban en la consulta del analizador por hash. Los resultados apuntan a la disponibilidad del enlace local como explicación del incidente de esa mañana. No prueban el motivo de cada pérdida ni resuelven por sí solos la validación prolongada del driver.
