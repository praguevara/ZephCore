# Preguntas que detectan regresiones de BBS

## Compatibilidad y aislamiento

- ¿El mapa corresponde a la placa? Dos geometrías válidas pueden ser incompatibles entre sí. Contrasta cada destino de la matriz con la referencia histórica del validador. En nRF comprueba aplicación, SD FWID, bootloader, NVS, LittleFS, HEX, UF2 y ZIP. En ESP compara aplicación y MCUboot, los dos slots, cabeceras, TLV, trailer y reserva. Un cargador antiguo puede usar como área temporal la cola de la aplicación.
- ¿Qué valida cada transporte? La marca ZTCOTA1 permite detectar discordancias de placa y tamaño del slot durante la subida HTTP. No acredita autenticidad ni identifica el cargador instalado. Verifica los caminos BLE y DFU por separado.
- ¿Sigue administrable el repetidor cuando falla el montaje? En /ext valida el volumen antes de cambiar preferencias. Protege archivos externos a /ext/bbs y conserva el margen de escritura para el resto del sistema. Diferencia ausencia, error de E/S y final de archivo real. Una lectura fallida durante repair debe conservar íntegro el original. Revisa las exclusiones de OTA, DFU, reset, reparación, apagado y cambio de rol.

## Capacidad y sincronización

- El presupuesto de reemplazo atómico por tablón se calcula como un décimo del volumen útil menos dos bloques. El coste real incluye la cabecera y la longitud de los campos compactados. El valor full estima registros largos. idx representa claves en RAM por ventana. No multipliques esos valores por el número de tablones para prometer capacidad.
- En BbsStore y PostWindow prueba más de dos ventanas, navegación en ambos sentidos, empates, pines, bajas, reutilización de huecos y reapertura. El espacio de trabajo se comparte con los registros de sync. Invalida el índice cuando cambie la fuente o se reutilice el buffer. Revisa los límites de los contadores en RAM y en disco. Evita añadir escrituras de índice a cada publicación.
- Comprueba el 90 % con todos los registros fijados. Si sustituir un único mensaje no deja suficiente espacio, conserva los demás. Contrasta mensajes cortos y largos por perfil y registra latencia de páginas profundas.
- La ventana compartida de 32 es independiente del índice local. Tras reset conserva la identidad de radio y renueva el origen de publicación. Verifica reingreso, revocación y convergencia alrededor de 31, 32 y 33 entradas. Lite excluye sync.
- Separa los reintentos de lectura del cliente de la recuperación de ruta del Companion. Si se pierde la respuesta de una escritura ya aceptada, repetirla con una marca temporal nueva puede duplicar la operación. Verifica remitente, sesión, ruta alternativa y deduplicación antes de ampliar reintentos.
