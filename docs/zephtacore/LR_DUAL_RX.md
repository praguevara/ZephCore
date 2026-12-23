# Recepción dual en LR11xx y LR20xx

## Qué provoca la pérdida

En la T1000‑E, una señal fuerte puede activar la detección de preámbulo sin que el LR1110 entregue el paquete. A 869,618 MHz, SF7, 62,5 kHz y CR 4/6, el receptor fijo en 0x22 favoreció a MeshCore. Cambiar a 0x1B invirtió el problema. La evidencia sitúa la pérdida en la adquisición o la cabecera, antes del parser. Se desconoce el comportamiento interno del demodulador que origina la asimetría.

Usamos una T1000‑E con LR1110 y un ThinkNode M1 con SX1262, Companion de laboratorio sobre 0347b714. Las sondas de 48 bytes llevan identificador y patrón comprobable. Exigimos confirmación de TX, RX_DONE sin error de cabecera ni CRC procesado, longitud exacta y coincidencia de todos los bytes desde el puntero del chip. Las potencias son las configuradas en TX. No hubo aislamiento RF ni atenuación calibrada.

- En la primera serie de 64 emisiones hubo 52 lecturas, incluidas 29 con HEADER_ERROR. En las 29, los 256 bytes del buffer eran cero antes de limpiarlo. No apareció ningún fragmento de ocho bytes en los fallos. Algunas pérdidas solo dejaron un preámbulo. El tráfico ambiental impide asociar cada IRQ a la sonda. Se conservan el filtro de cabecera válida y las comprobaciones de integridad.
- Barrido SF7 a 62,5 kHz y −9 dBm con preámbulos nativos. Se enviaron 256 pares más seis pares de control. Las 524 ventanas registraron preámbulo y los 14 controles con palabra idéntica en RX y TX coincidieron. De las 256 palabras, 20 captaron MeshCore, 40 Meshtastic y 196 ninguna. La intersección quedó vacía. Una muestra por combinación puede omitir candidatos. El barrido a 125 kHz tampoco encontró intersección, pero usó 869,550 MHz y 16 símbolos para ambos.
- En SF6 a 62,5 kHz, 0xC3 recibió 10/10 de cada tipo con 32/16 símbolos a +22 dBm. En SF7, manteniendo el resto, recibió 1/4 y 0/4. En SF6 a 125 kHz, 0x22 recibió 12/12 de cada tipo con 32/16. En el SDK Semtech a8ddc54, fine_synch aparece en lr11xx_radio_get_lora_time_on_air_numerator. El cálculo de tiempo en aire no habilita esa sincronización en SF7. SetLoRaModulationParams expone SF, BW, CR y LDRO.
- A +22 dBm con RX 0x22 y CR receptor 4/6, los CR de TX 4/5, 4/6, 4/7 y 4/8 dieron respectivamente 2/2, 3/3, 2/2 y 2/2 en MeshCore y cero aciertos en Meshtastic. Los controles nativos sí recuperaron los cuatro CR. La cabecera explícita usa 4/8 y anuncia el CR del payload. Véanse §§7.2.13, 8.2.2 y 8.3.1 del [manual del LR1110](https://manualzz.com/doc/89606222/semtech-lr1110-lora%C2%AE-transceiver-user-manual).

## Ventana y límites

MeshCore transmite 0x12 con 32 símbolos hasta SF8 y 16 después. Meshtastic transmite 0x2B con 16. La diferencia de 16 símbolos da 32,768 ms en el perfil original. En RX dual continua empezamos con 0x2B para el preámbulo corto. Tras atender PREAMBLE_DETECTED, cambiamos a 0x12 sin salir de RX para el largo. Volvemos a 0x2B al rearmar o al terminar la ventana, incluso si el preámbulo era ruido. Un emisor MeshCore antiguo de 16 símbolos en SF7 puede perderse.

La referencia de tiempo es la atención de la IRQ. Para Ts en microsegundos, Ts = 10⁶ × 2^SF / BW_Hz. Se redondean al microsegundo más próximo 40000 × Ts / 2048 para el primer cambio y 62000 × Ts / 2048 para la permanencia posterior.

| SF | BW kHz | Cambio ms | Permanencia ms | Evidencia |
|---|---|---|---|---|
| 7 | 62,5 | 40 | 62 | Banco LR1110 |
| 7 | 125 | 20 | 31 | Cálculo |
| 8 | 62,5 | 80 | 124 | Cálculo |

La latencia de IRQ, el tick y la cola del sistema no escalan necesariamente con Ts. Quedan por medir otros perfiles, señales débiles, consumo, colisiones y LR2021 físico. Los detectores auxiliares del LR2021 usan SF distintos y mantienen 0x22 en dual. Una IRQ de preámbulo en el LR20xx ya no provoca el reinicio por IRQ desconocida cuando se ha enrutado para esta función.

El driver usa una tarea diferida por dispositivo en su cola DIO, con el mutex de radio. No se repite el disparo mientras hay una ventana activa. Se ignoran preámbulos con IRQ terminal o cabecera válida simultánea. El rearme y la configuración cancelan el trabajo pendiente. Un fallo de bus durante la recepción no la aborta, porque la capa común olvidaría el callback y nadie volvería a escuchar. Si el chip sigue en RX se relee la IRQ mientras DIO1 siga alto. Si pudo salir de RX, si BUSY agota la espera o si falla una escritura diferida, se reinicia el chip y se rearma. Como el preámbulo recogido por DIO1 se borra del chip, su hora queda en `preamble_taken_at_ms` y `isReceiving()` cierra la puerta de TX hasta la cabecera, el fin o el margen de preámbulo (82 ms en SF7/62,5). Los LR20xx ya devolvían 0 ante un fallo de lectura, y con ciclo de sueño mantienen 0x22 sin anotar el preámbulo. Si falla la propia recuperación, la recepción termina y vuelve con la siguiente transmisión o reconfiguración. Una sonda CAD que se queda en RX cancela el cambio de palabra que hubiera a medias y vuelve a 0x2B. Se conservan los parámetros de TX, el formato en aire, el modo MeshCore exclusivo y el SX126x. Con preámbulos iguales se mantiene 0x22. MeshCore Arduino 0679dbef, src/helpers/radiolib/CustomLR1110.h y CustomLR2021.h, gestiona la detección de actividad sin esta política dual del fork.

## Resultados del prototipo

A 28 ms se perdió la sonda corta. A 35 y 42 ms pasó un par por valor. A 40 ms pasaron 6/6 de cada clase. En automático, a +22 dBm pasaron 17/18 MeshCore y 18/18 Meshtastic. A −9 dBm pasaron 6/6 y 6/6. Total 47/48. La ventana fallida carecía de preámbulo y se desconoce el motivo. El control fijo en 0x2B dio 0/3 y 3/3.

Con canales privados de Companion se recuperaron 15/16 textos directos de 46 a 117 bytes y 4/4 en una repetición dirigida. En la serie principal a +22 dBm se recibieron 4/4 por protocolo. A −9 dBm se recibieron 4/4 MeshCore y 3/4 Meshtastic. Se comprobó el texto descifrado en el host desde la captura del chip y se excluyeron los reenvíos. El CRC erróneo de la ventana fallida podría pertenecer a otra emisión. Esta prueba no verifica la cola de la app.

## Reproducción en firmware integrado

Compilar Companion con boards/common/zephtacore.conf, comparar fork/dev 13ac8642 y la rama con el cambio. Configurar el mismo perfil en ambos nodos, activar mt.enable y alternar textos identificables de dos canales privados. Excluir duplicados y copias con saltos. En sondas instrumentadas, confirmar cada envío y comparar el patrón completo. Las pruebas ZTC-LRSYNC de host simulan la cola y la escritura SPI. No modelan la adquisición RF.

En la versión anterior (80813f2d), con set rxduty 1 y reinicio, había que comprobar por separado el modo real. El cálculo de LoRaRadio usa el preámbulo mínimo P en dual. Con P=16 y D=8 en SF7 no se cumple P > 2D+1, por lo que la configuración normal sigue en RX continua. Al desactivar mt.enable, P=32 permite dormir. Si un perfil personalizado arma RX duty en dual, se conserva 0x22. No se programa una escritura SPI diferida durante el sueño porque el flanco NSS puede finalizar el ciclo. No se ha reducido el umbral de detección.

En la primera carga integrada Companion sobre 13ac8642, la T1000‑E confirmó rxduty=1 y mt.enable=on tras reiniciar. Enviamos cuatro pares de textos privados desde el M1. Las cuatro tramas directas MeshCore coincidieron por contenido, MAC y timestamp en el registro Companion. En cada ventana Meshtastic subió el contador heard y llegó un aviso de mensaje. Había tráfico ambiental y el registro de paquetes MeshCore excluye tramas extranjeras. No se leyó la cola del usuario, por lo que estos avisos no demuestran cuatro coincidencias de contenido. Se retiraron los canales de prueba en ambos nodos.

En la T1000‑E, con 5 ms de TCXO y 1,5 ms de transición adicional, el control MeshCore exclusivo calcula 35 762 µs de RX y 22 684 µs de sueño. Son valores calculados. La prueba de producción con el modo dual activo valida el funcionamiento con la preferencia habilitada, sin demostrar sueño físico ni ahorro de energía.

## Candidata LR11xx con ciclo dual

La ruta nueva se limita a LR11xx dual, SF7, BW 62,5 kHz y preámbulos 32/16. Sin cambiar la preferencia rxduty, se usa D5 y la ventana calculada a partir del preámbulo corto para el sueño y del largo para la escucha. Si no queda tiempo suficiente para dormir, se conserva la recepción continua. No cambia la ventana de los LR20xx.

En cada rearme se selecciona 0x2B. El primer preámbulo sin cabecera ni evento terminal inicia una recepción individual de 2 × RX + sueño. Se programa un solo cambio a 0x12 a los 35 ms. El evento terminal vuelve a armar el ciclo. Solo se reconocen las IRQ observadas y CMD_ERROR. Si llega una IRQ terminal entre lectura y borrado, DIO1 queda alto y el manejador existente procesa esa IRQ en otra pasada. La medida del ruido se difiere a la primera mitad de una ventana recién armada.

El [ensayo instrumentado](lr-rx/STABILITY.md) documenta la reproducción con borrado global. Los parches históricos se aplican sobre 80813f2d en el orden indicado allí. Las pruebas ZTC-LRSYNC-004 a 006 verifican las ventanas, la carrera sobre el driver extraído y los errores de lectura, standby, borrado y SetRx. Con la captura 0x10 y eventos tardíos 0x440, el control que borra todo entrega 0 en la segunda pasada y la máscara selectiva conserva 0x440. El binario de la candidata para Companion dual T1000-E ocupa 445300 bytes de flash y 233320 de RAM. En la [comparación física](lr-rx/irq-ab.csv) hubo 6/6 sondas tras tres inyecciones selectivas y 0/2 tras una con borrado global. Se alternaron textos privados con la candidata limpia. Sigue pendiente completar 24–48 h sin silencios. El tiempo programado de sueño no equivale a una medición de consumo.

## Por qué rxduty casi no ahorra con Meshtastic

La palabra de sincronismo y el ciclo de sueño son problemas distintos. La palabra decide qué red se reconoce; el preámbulo decide cuánto se puede dormir. El SX126x oye ambas redes con una sola palabra híbrida (0x14B4) y el LR necesita cambiarla a mitad del preámbulo, pero los dos tienen el mismo límite para dormir.

El sueño, incluida la transición, debe caber en (P − 2D − 1) símbolos, donde P es el preámbulo más corto que hay que captar y D los símbolos que necesita la detección (`zc_lora_rx_duty_window()`).

| Chip y modo, SF7/62,5 | P | D | Símbolos disponibles | Resultado |
|---|---|---|---|---|
| SX126x, solo MeshCore | 32 | 8 | 15 | Duerme |
| SX126x o LR20xx, con Meshtastic | 16 | 8 | −1 | RX continua |
| LR1110, con Meshtastic | 16 | 5 | 5 | Duerme un 5,86 % nominal |

D = 8 es la cifra de Semtech para el SX126x (AN1200.36). D = 5 solo se ha medido en el LR1110. Aplicado al SX126x daría como mucho 9,7 ms de sueño por ciclo, menos la transición, a cambio de un riesgo de pérdidas sin medir. Con SF9 o superior MeshCore también usa 16 símbolos, así que `rxduty` queda en RX continua incluso sin Meshtastic. Seguimiento en el [#141](https://github.com/xejarque/ZephtaCore/issues/141).

## Ciclo dual experimental en la T1000‑E

En una segunda prueba instrumentada se confirmó SetRxDutyCycle en lugar de la ruta continua. El [informe del banco, los parches y el script](lr-rx/README.md) detallan cómo repetirla. Con D = 5, sueño limitado por el preámbulo de 16 símbolos y escucha dimensionada para el de 32, se recuperaron 44/44 sondas de 48 bytes entre 30 y 40 ms, repartidas a partes iguales entre ambos protocolos. El control adicional a 24 ms perdió dos sondas Meshtastic. A 46 ms y al volver a 35 ms pasaron todos los pares. El total dual con ciclo fue 54/56 y el subconjunto a 35 ms fue 32/32. El primer cambio se disparó tras la IRQ de preámbulo. La vuelta a 0x2B se hizo al rearmar. La fracción de sueño nominal fue del 5,86 % en reposo. Este resultado corresponde al LR1110 y al perfil SF7/BW62,5. El umbral D = 8 continúa vigente en producción. No hay medición eléctrica ni caracterización de sensibilidad.

## Verificación de la integración

El build Companion dual de T1000‑E pasó de 443 380 a 444 276 bytes de flash y de 233 256 a 233 320 bytes de RAM frente a 13ac8642. Se comprobó que la imagen final coincide byte a byte con la de la prueba de textos. Se compilaron también MeshTracker X1 Companion dual, ThinkNode M1 Companion dual, T1000‑E Companion sin Meshtastic y T1000‑E repetidor dual. Solo se ejecutó el nuevo firmware en la T1000‑E Companion. El M1 emisor mantuvo la imagen de diagnóstico. La suite de host en macOS pasó 692/692 con `python3 tests/run.py run`.

## Datos del banco

- [Barrido SF7 a 62,5 kHz](lr-rx/sf7-bw62.csv). Una fila por palabra RX con totales enviados y coincidencias por protocolo.
- [Control de CR, ventana única y modo automático](lr-rx/ventanas.csv). M indica MeshCore y T indica Meshtastic. match vale 1 si se recuperó la sonda íntegra. Los contadores de IRQ incluyen tráfico ambiental. En automático, trace contiene retardo, fase, cambios, restauraciones, tiempos de ambas escrituras desde el preámbulo y errores de comando y planificación.

## Revisión de las demás familias

| Familia | Comportamiento del firmware | Evidencia y límites |
|---|---|---|
| SX1261/2/8, LLCC68 y STM32WL | El adaptador `radio_ops_sx126x.cpp` selecciona 0x14B4 en RX dual. El parche 0003 aplica la palabra TX tras superar LBT y restaura la de RX en `sx126x_rx_prepare`. | Los casos ZTC-SXSYNC-001 y 002 compilan los helpers del parche y el mapa del adaptador. Comprueban escritura, sentido, preámbulo, GFSK y errores con bus simulado. Solo el SX1262 del M1 pasó por el banco. |
| SX127x | `radio_ops_sx127x.cpp` usa LoRa Basics Modem sin control de sync por dirección ni preámbulo TX independiente. `supportsForeign()` exige ambas capacidades. | Solo MeshCore. Los casos UNIT-LBM-CRC cubren el indicador de CRC. Falta hardware para medir recepción. |
| LR11xx y LR20xx | El detector principal usa la ventana descrita arriba. | Medido en LR1110. En LR20xx solo se verificaron compilación y lógica común. |

En SX126x se mantienen las palabras nativas 0x1424 y 0x24B4 al transmitir. Aplicar una segunda escritura temporizada como en LR añadiría una IRQ y trabajo de SPI sin evidencia de mejora en esta familia. Las pruebas de helpers no miden sensibilidad, consumo ni tasa de pérdidas en la red.

El [seguimiento tras uso prolongado](lr-rx/README.md#seguimiento-tras-uso-prolongado-y-tx-local) registró 7/10 coincidencias adicionales a 35 ms, incluidas dos pérdidas consecutivas al reconectar. Las 32/32 iniciales no garantizan estabilidad a largo plazo.

En las siguientes sesiones se capturó un bloqueo persistente de BUSY en la transición a standby al medir ruido. Véanse la [traza del primer fallo y los controles de estabilidad](lr-rx/STABILITY.md). Las pérdidas aisladas del canal y el bloqueo persistente se contabilizan por separado.
