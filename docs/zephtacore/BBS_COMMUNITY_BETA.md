# Beta comunitaria de la BBS

Usa un repetidor de banco que puedas recuperar por cable. Excluye los nodos de montaña, los que prestan servicio a terceros y las placas sin una imagen anterior recuperable. La actualización o el restablecimiento pueden borrar mensajes. La beta no garantiza conservar la BBS.

## Elegir una imagen

| Destino | Perfil | Evidencia previa y límite |
|---|---|---|
| ProMicro SX1262 | Lite experimental, 160 KiB | Renode probó la lógica sobre RAK4631. Falta validar el cargador instalado. |
| ProMicro LR2021 | Lite experimental, 160 KiB | Placa en desarrollo. Verificar el modelo de radio y conservar el UF2 funcional propio. |
| Heltec V4.3 | Repetidor con BBS interna de 16 MiB de flash total | Hay resultados físicos de una versión anterior. Repetir dos actualizaciones con la candidata. |
| ThinkNode M1 y QSPI compatible | BBS completa en /ext/bbs | Se necesita un volumen externo preparado. Un fallo de montaje debe dejar disponible el repetidor. |
| ESP32 de 4 u 8 MiB | Repetidor convencional | Las reservas de laboratorio siguen fuera del instalador normal. |

Lite ofrece tablones locales y correo sin sincronización. El Companion, incluida la T1000-E de prueba, es cliente. El repetidor arranca con la BBS desactivada por defecto en instalaciones nuevas.

## Preparación y vuelta atrás

1. Anota modelo exacto, radio, versión de bootloader y SoftDevice, firmware, rol, identidad pública y configuración. Guarda una copia privada y el firmware anterior. Comprueba que puedes entrar en el modo USB de recuperación antes de instalar. Si no puedes, detente.
2. En el artefacto de laboratorio verifica los hashes con `shasum -a 256 -c SHA256SUMS` o `sha256sum -c SHA256SUMS`. Elige el fichero del modelo exacto. Los hashes permiten detectar daños en la descarga. El ZIP de DFU es para cargadores compatibles. No intercambies imágenes SX1262 y LR2021.
3. En ProMicro con UF2, entra en el cargador según las instrucciones de la placa y copia el UF2 a la unidad de arranque. Si falla el arranque, vuelve a entrar en el cargador y restaura el UF2 anterior del mismo modelo. Si no aparece la unidad, detén el ensayo. No sustituyas el SoftDevice ni el cargador.
4. En ESP32 conserva las instrucciones de recuperación USB y los binarios originales de la misma placa y mapa. Si falla OTA, utiliza su modo de descarga y el método de recuperación del fabricante. Evita el borrado completo. No escribas la imagen de aplicación en la dirección del cargador.

## Ensayo y reporte

- Antes de activar la BBS, comprueba identidad, permisos, radio y administración. Usa `mc.bbs.status` y `mc.bbs.enable on`. Si el volumen interno es virgen, `mc.bbs.reset confirm` **borra la BBS y sus enlaces de sincronización**. Espera al resultado y vuelve a activarla. Si falla el montaje de /ext, revisa el almacenamiento y conserva los archivos ajenos.
- Publica mensajes cortos y largos, fija uno y comprueba su persistencia tras reiniciar. Verifica borrado por el autor, correo privado, cambio de BBS y reconexión del cliente. En perfil completo prueba sync, pérdida de ruta y reincorporación. Anota tiempo de respuesta y duplicados.
- Con la BBS detenida, prueba `mc.bbs.repair` y consulta el estado. Comprueba dos actualizaciones compatibles seguidas con recuperación local disponible. Registra el transporte real. En QSPI verifica que un archivo testigo fuera de /ext/bbs conserve el mismo hash.
- Reserva los cortes de alimentación para laboratorios que acepten perder el equipo o sus datos. No los hagas durante el flasheo del cargador.

En el informe incluye modelo y revisión, radio, cargador, perfil, SHA del artefacto, versiones inicial y final, transporte, pasos, resultado esperado y observado, logs y método de recuperación. Omite claves, PIN, contraseñas y contenido privado. Ante pérdida de arranque, identidad o administración, detén la prueba y avisa para retirar el perfil afectado.
