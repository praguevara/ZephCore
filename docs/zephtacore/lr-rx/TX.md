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
