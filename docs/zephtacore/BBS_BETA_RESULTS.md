# Beta BBS · informe de software

La primera validación de `codex/bbs-beta` partió de `dev` en 6e69dea9. El código evaluado corresponde al commit local b4655b77 anterior al rebase, con Zephyr e642f1831c70a4596f5187e4c2b25f8e8e7cf5a4 y cliente zephbbs-app 129d9a9. La revisión posterior incorporó la PR #63 de salas sobre 3090dba0 y corrigió la comprobación de duplicados entre ventanas en repair. Los hashes, mediciones y simulaciones de este informe corresponden al ensayo previo. Para los binarios de integración se debe consultar la CI de la PR. La versión declarada sigue siendo 1.19.1-ztc.1. No se ha publicado una release ni utilizado hardware físico.

## Resultados locales

- Host macOS arm64 con ASan y UBSan, detección de fugas desactivada. **682/682** en la última ejecución completa. En ejecuciones previas hubo timeouts de 10 s bajo carga concurrente. Se mantuvo el timeout original.
- Pruebas nuevas de más de dos ventanas de índice, navegación en ambos sentidos, reparación, rotación, pines y fallo de lectura. El índice local ya no limita el número de registros al tamaño de la RAM reservada. Las páginas profundas requieren lecturas adicionales. El formato del contador sigue limitado a 65.535 registros por tablón y prevalece el presupuesto de bytes.
- Cuatro pruebas de mapas con y sin el árbol Zephyr presente, tres pruebas del arnés y 133 web del firmware. El verificador de manifiestos encontró 48 manifiestos sin errores. Los 21 destinos nRF y 11 ESP32 sysbuild de la matriz tienen referencia histórica. Se compilaron las once combinaciones de la tabla.
- Cliente. 331 pruebas Bun y 30 escenarios Exact web superados. Exact informó de cinco avisos de presentación, incluidos los colores fijos del tema phosphor y el aspecto de botones deshabilitados. No se modificó el diseño. La recarga de la demo puede cambiar el estado transitorio.
- Renode con RAK4631. Pasaron ciclo de vida y aislamiento, sync bidireccional de dos nodos, privacidad, DM desde Companion y rotación Lite. Los SHA de los UF2 importados coinciden con la tabla. En Lite quedaron 134 de 140 posts tras reinicio y reparación, con 36 de 160 KiB usados. El presupuesto de reemplazo atómico del archivo provocó la rotación antes del 90 % global. La reparación comprobó 134 registros sin cambios.
- QEMU ESP32-S3. Pasó el ensayo de actualización MCUboot de V4.3 con conservación de la reserva, NVS y LittleFS. Este ensayo no utiliza Wi-Fi ni verifica la sesión HTTP.

## Imágenes locales verificadas

Valores del enlazador en bytes. En ESP32 se indica dram0_0_seg. El SHA-256 corresponde al UF2 en nRF y al binario firmado en ESP32. Los archivos ZIP de DFU también pasaron el control de mapa. Estos hashes identifican los ficheros locales y pueden variar al recompilar en CI.

| Placa | Perfil | Flash | RAM | Comprobación | SHA-256 |
|---|---|---:|---:|---|---|
| rak4631 | Lite simulada | 388976 | 118628 | nRF application ends at 0x84f70, limit 0xa8000 | 82388e3085e7797f6805f52e92e798a99e5276746dc8188c0cd7842d5e781343 |
| rak4631 | Completa simulada | 428084 | 165540 | nRF application ends at 0x8e834, limit 0xa8000 | 0ee76ce3fa9e418211bd2045dc3d5471442bcd01e0c6ab284f7523868e0c3ce8 |
| rak4631 | Companion | 476096 | 231464 | nRF application ends at 0x9a3c0, limit 0xd0000 | f73ccff898981c4bc764de39962d401d87d16afe8424045de3eed5cb6abe86f6 |
| promicro_sx1262 | Lite | 388080 | 119204 | nRF application ends at 0x84bf0, limit 0xa8000 | 314c6f3428e1bdb21aa4feb4cdf1ce5acd69a8d53375a51fcdf03f43f2f506c7 |
| promicro_lr2021 | Lite | 360740 | 119204 | nRF application ends at 0x7e124, limit 0xa8000 | 52916e3bdaf854b05de205fceceee97285b049911c4199a1fa06c809bf7f3410 |
| promicro_sx1262 | Estándar | 347664 | 107876 | nRF application ends at 0x7ae10, limit 0xd0000 | 0ffa253c1a5edad135ab1da4d264b5349a259e2b9db8d57b94758c2209616aaf |
| promicro_lr2021 | Estándar | 320160 | 107876 | nRF application ends at 0x742a0, limit 0xd0000 | 489283a35fd5c55d580a9f502585741b02c0d4cda832d402cdfb5530589010d8 |
| thinknode_m1 | Completa QSPI | 438712 | 170476 | nRF application ends at 0x911b8, limit 0xd0000 | 841710eb23a8382b9e7e75d4a2773de5a51848a3d48171e0af89a55e64ef1c9b |
| heltec_wifi_lora32_v43 | Interna 16 MiB | 1039172 | 315712 | ESP signed image 1039340 bytes, limit 3145728 | 0c258cbe1375408fc0afa62723b6e0ff734d136b8911c3e8ddfc2801d6e529ad |
| heltec_wifi_lora32_v3 | Interna 8 MiB | 1038500 | 356816 | ESP signed image 1038668 bytes, limit 2097152 | 427a04765e13ebad8651f1697bcd98633c08f2c4b26f81d2dc746f3fcd0d1e51 |
| xiao_esp32s3 | Lite 4 MiB | 947316 | 303696 | ESP signed image 947484 bytes, limit 1572864 | 3fd9dd7889b3b2a84d8165a7a630484579f864c46e1194166cb70a4eab7b91ec |

## Pendiente antes de promocionar

- Ejecutar el workflow en CI sobre la revisión que se vaya a distribuir, revisar el diff contra dev y asignar una versión nueva. Comprobar el catálogo publicado y los hashes del artefacto de laboratorio. No se ha ejecutado una publicación desde esta rama.
- Los seis escenarios largos de Renode de reingreso, cadena, recuperación de ruta, revocación, ventana de 32 y malla de cuatro nodos quedan fuera de esta ejecución por la limitación conocida del RTC1. Verificar de nuevo tras corregir el simulador o en el banco comunitario.
- Completar la [matriz física de la comunidad](BBS_COMMUNITY_BETA.md), incluidos los bootloaders reales de ProMicro, cortes de alimentación, dos OTA, BLE, rendimiento de páginas profundas y uso real de RAM de V3. Mantener la instalación convencional en repetidores remotos.
- Véanse el [plan](BBS_SAFE_STORAGE_PLAN.md), la [skill de la beta](../../.agents/skills/bbs-beta/SKILL.md) y la [skill de emulación](../../.agents/skills/meshbench/SKILL.md) para repetir las comprobaciones.
