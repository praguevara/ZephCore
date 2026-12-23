# Banco de RX duty cycle y sincronización dinámica

Ensayo físico, Companion dual sobre fork/dev 13ac8642 más los cambios de [recepción LR](../LR_DUAL_RX.md). M1 con SX1262 como emisor y T1000‑E con LR1110 como receptor. Las sondas usan preámbulos y palabras nativos de MeshCore y Meshtastic, sin mensajes de usuario. Ambos nodos comparten 869,618 MHz, SF7, BW 62,5 kHz y CR 4/6.

## Cómo se distingue el ciclo real

La preferencia rxduty indica la intención del usuario. En la imagen de banco, el comando USB `bank` lee contadores de RAM sin consultar el transceptor. El modo 1 indica que la última orden de recepción aceptada por el SDK fue SetRx. El 2 indica SetRxDutyCycle con tiempos de escucha y sueño en microsegundos. Los tiempos se registran después del redondeo a ticks de Zephyr (32 768 Hz), antes de convertirlos a pasos RTC del LR1110. Los campos siguientes son la palabra de la última sonda íntegra, su identificador, el total de coincidencias y el número de intentos de escribir 0x12. Los tiempos antiguos pueden permanecer al volver al modo 1.

El indicador de modo prueba qué comando envió el driver con retorno correcto. Leer GetStatus durante el sueño generaría un flanco NSS que interrumpe el ciclo. Para medir cuánto tiempo duerme de hecho el chip y el consumo de la placa se necesita instrumentación externa.

## Por qué cambiamos dos tiempos

En este perfil Ts = 2048 µs. Con preámbulo corto P = 16, margen del 5 % y 6500 µs de transición, el presupuesto para dormir es (P − 2D − 1) × Ts × 0,95 − 6500 µs. D es la reserva de símbolos para la detección. Con D = 8 el presupuesto ni siquiera permite el ciclo. D = 6 también es insuficiente. D = 5 es el mayor entero que deja más de los 2000 µs mínimos de sueño exigidos por el cálculo del proyecto.

1. El preámbulo corto limita el sueño. D = 5 permite 3228 µs antes del redondeo.
2. El preámbulo largo limita la escucha. Tras detectar preámbulo, el modo RX del LR1110 prolonga la ventana a 2 × RX + sueño. Se dimensiona para (32 + 14) × Ts = 94 208 µs, de donde RX = 45 490 µs. Usar 16 para los dos cálculos solo reservaría 61 440 µs para llegar a la cabecera.
3. En cada rearme se escribe 0x2B antes de iniciar el ciclo. La IRQ de preámbulo inicia una única escritura de 0x12 durante la ventana extendida. Se evita la segunda escritura temporizada de RX continua. El rearme habitual tras recepción, error o timeout restaura 0x2B. El retardo se mide desde la atención de la IRQ y puede variar con la fase de despertar.

Con los valores que recibió el driver, la fracción nominal de sueño en reposo es 3235 / (45502 + 3235 + 6500) ≈ 5,86 %. Esto no equivale a un ahorro de batería del 5,86 %. Hay que contabilizar la transición, la actividad del procesador y el tráfico. El margen reducido podría empeorar la recepción con SNR bajo. Este experimento no modifica los valores predeterminados.

## Resultados

| Serie | Potencia M1 | Retardo | MeshCore | Meshtastic | Modo registrado |
|---|---|---|---|---|---|
| [Control dual con D = 8](controls.csv) | +22 dBm | 40 ms | 2/2 | 2/2 | RX continua |
| [Control MeshCore exclusivo con D = 8](controls.csv) | +22 dBm | Sin cambio | 8/8 | Sin envío | RX 35 767 µs, sueño 22 706 µs |
| [Primera serie dual D = 5](duty-35.csv) | +22 dBm | 35 ms | 4/4 | 4/4 | RX 45 502 µs, sueño 3235 µs |
| [Barrido dual D = 5](duty-sweep.csv) | +22 dBm | 40, 30, 37, 33 y 35 ms | 10/10 | 10/10 | Mismo ciclo |
| [Potencia reducida D = 5](duty-low.csv) | −9 dBm | 35 ms | 8/8 | 8/8 | Mismo ciclo |

Los controles se hicieron con instrumentación de modo y coincidencias sobre la versión ordinaria antes de cargar el parche experimental. Las tres series duales con D = 5 sumaron 44/44, una escritura de 0x12 por ventana observada y cero reinicios por timeout registrados. En el barrido solo se enviaron dos pares por retardo. Elegimos 35 ms como punto intermedio del intervalo ensayado. No se ha demostrado un óptimo. La potencia se configuró en el emisor y no se midió la atenuación. El resultado a −9 dBm entre equipos próximos no caracteriza el límite de sensibilidad.

### Control temporal y recuperación

En el [último ensayo a +22 dBm](duty-edges.csv) se cambió únicamente el retardo sin reiniciar la placa. A 24 ms se recibió MeshCore 2/2 y Meshtastic 0/2. En dos ventanas hubo más de una escritura de 0x12, de modo que no se puede descartar actividad ajena. A 46 ms pasaron 2/2 de cada protocolo. Al volver a 35 ms pasaron otros dos pares completos. El fallo temprano concuerda con cambiar la palabra antes de que termine la sincronización de la trama corta. No se conoce la frontera exacta y 46 ms no constituye un límite superior verificado.

Incluyendo las pruebas de los extremos, se recibieron 54/56 sondas duales (28/28 MeshCore, 26/28 Meshtastic). A 35 ms fueron 32/32 (16 por protocolo). La consulta final devolvió `RX 2 45502 3235 43 39 54 83` y cero reinicios por timeout. Las 83 escrituras incluyen actividad entre ensayos. El M1 volvió a +22 dBm. La T1000‑E quedó en la imagen experimental en dual con rxduty activado y 35 ms de retardo. Las pruebas no incluyen textos de aplicación durante el ciclo ni recuperación después de TX local.

## Repetición

Los dos parches son exclusivamente para imágenes de laboratorio. No se incluyen en el proceso de compilación normal. Usar dos árboles separados de esta revisión, aplicar solo el parche indicado en cada uno y compilar desde la raíz con el entorno del proyecto. El M1 usado en el banco ya tenía la instrumentación de 0347b714. El parche de TX conserva los cambios que usa el M1 y omite la captura de otro receptor.

```sh
# Árbol del M1
git apply docs/zephtacore/lr-rx/transmitter.patch
west build --pristine -b thinknode_m1 zephcore -d build-tx -- -DEXTRA_CONF_FILE=boards/common/zephtacore.conf

# Árbol de la T1000-E
git apply docs/zephtacore/lr-rx/receiver.patch
west build --pristine -b t1000_e zephcore -d build-rx -- -DEXTRA_CONF_FILE=boards/common/zephtacore.conf
```

Cargar cada imagen en su placa. En la T1000‑E, activar `mt.enable on` y `set rxduty 1`, reiniciar y comprobar el perfil en ambos nodos. Usar pyserial y pasar los puertos del receptor y del emisor en ese orden. El primer comando solo consulta el estado. Los demás transmiten en el aire. Verificar antes frecuencia, potencia y límites locales de emisión.

```sh
python3 docs/zephtacore/lr-rx/probe.py "$RX" "$TX"
python3 docs/zephtacore/lr-rx/probe.py "$RX" "$TX" --send MTMTMTMT
python3 docs/zephtacore/lr-rx/probe.py "$RX" "$TX" --send TMMT --delays 40000 30000 37000 33000 35000
# Tras ajustar el M1 a −9 dBm
python3 docs/zephtacore/lr-rx/probe.py "$RX" "$TX" --send MTMTTMMTMTTMMTMT
# Tras devolver el M1 a +22 dBm
python3 docs/zephtacore/lr-rx/probe.py "$RX" "$TX" --send MTMT --delays 24000 46000 35000
```

El host cambia el retardo con `dcus` antes de cada serie. Solo el emisor recibe el tipo de la siguiente sonda. Se esperan al menos tres segundos más una pausa aleatoria entre ensayos. El identificador va en el sexto byte. Los cuatro primeros contienen ZLRA, el quinto contiene la palabra TX y el resto sigue el patrón del parche. Se confirma el fin de TX en el M1. Para contar un éxito se comprueba la entrega del driver sin error de cabecera ni CRC, longitud 48, patrón, palabra, identificador y avance del contador. Un evento ambiental puede incrementar switches o restarts. El primero es un delta por ventana y el segundo un acumulado desde el arranque. Ninguno demuestra por sí solo que se recibiera una sonda.

## Seguimiento tras uso prolongado y TX local

Serie independiente de las 32/32 iniciales. Se mantuvo la imagen D5, SF7, BW 62,5 kHz, CR 4/6 y 35 ms. El M1 confirmó TX. Al observar latencias USB de varios segundos se amplió a 18 s el límite de lectura del script local para las dos últimas tandas. Los tiempos de radio siguieron iguales.

| Estado de la T1000‑E | MeshCore | Meshtastic | Registro |
|---|---:|---:|---|
| Al reconectar USB | 0/1 | 0/1 | [Serie interrumpida](duty-reconnect.csv) |
| Tras desactivar y activar mt.enable | 2/2 | 2/2 | [Rearme](duty-toggle.csv) |
| Tras transmitir desde la T1000‑E | 2/2 | 1/2 | [Vuelta a RX](duty-postlocal.csv) |

Al reconectar, el contador de escrituras seguía en 4121, con 54 coincidencias. Las dos sondas no movieron ninguno. Falló la siguiente consulta de modo por USB y se detuvo la serie. Las lecturas posteriores confirmaron los mismos contadores. El modo 2 registra el último comando aceptado, sin garantizar que siga escuchando. Se desconoce la causa de la interrupción. Para distinguir una IRQ ausente de un bloqueo del host hay que capturar DIO1, BUSY y NSS durante el fallo antes de intervenir.

Entre las dos últimas tandas enviamos cuatro textos privados desde la T1000‑E al M1 en orden M T M T. Los dos MeshCore directos coincidieron en MAC, contenido y tiempo. En ambas ventanas Meshtastic el contador heard del M1 aumentó en dos y hubo aviso 0x83. Con tráfico ambiental y sin leer la cola del usuario, el contenido Meshtastic queda sin verificar. Se retiraron los canales temporales de ambos nodos. La sonda 126 de la vuelta a RX no coincidió pese a dos intentos de cambio de palabra en esa ventana. El último registro fue `RX 2 45502 3235 43 128 61 4155`, con cero reinicios por timeout. D5 sigue siendo experimental.

## Investigación de estabilidad

La [última prueba de tres horas](STABILITY.md#resultado-de-la-prueba-de-tres-horas) terminó sin bloqueos de BUSY ni recuperaciones. Se recibieron 27/28 sondas durante la prueba y 51/52 incluyendo los controles de la misma imagen. La prueba se limita al LR1110 del banco.

El [análisis del bloqueo de BUSY](STABILITY.md) separa pérdidas aisladas de un parón persistente y recoge las pruebas de muestreo de ruido. La imagen de diagnóstico extendida usa receiver-stability.patch en lugar de receiver.patch. Los experimentos de esta sección se mantienen fuera del firmware de producción.

[Diagnóstico de TX y repeticiones](TX.md) con pruebas de host, MeshBench y dos nodos físicos.
