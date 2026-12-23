---
name: bbs-beta
description: Revisar una beta de ZephtaCore BBS, comparar dev con una release y comprobar mapas de flash, capacidad, recuperación, pruebas host, clientes y artefactos nRF52 o ESP32. Para simulaciones de radio y MCUboot usar también meshbench.
---

# Preparar una beta BBS

Parte de la tarea actual. Si solo se pide revisar, limita el trabajo a la lectura. Si se autorizan pruebas de software, mantén fuera del ensayo el USB físico, la radio real y la publicación salvo petición explícita.

## Identificar la versión

- Sigue AGENTS.md. Si existe .codegraph, usa CodeGraph primero. Consulta [plan](../../../docs/zephtacore/BBS_SAFE_STORAGE_PLAN.md), [validación](../../../docs/zephtacore/BBS_STORAGE_VALIDATION.md) y [ztc ADR 0042](../../../docs/adr/ztc/0042-bbs-safe-storage.md). Distingue resultados históricos, código integrado y evidencia del candidato.
- Revisa `git worktree list`, `git status -sb`, `git remote -v` y `git ls-remote fork refs/heads/dev refs/heads/master`. Comprueba qué remoto es el fork. Compara los SHA reales con `git diff --stat`. Una rama local master puede ir atrasada. Una etiqueta no acredita la publicación de binarios. Comprueba por separado el remoto del cliente zephbbs-app.
- Usa [la guía de entorno](references/entorno.md) antes de invocar west. La comprobación de parches de CMake puede restaurar ficheros del SDK si la revisión es incorrecta.

## Validar

- Ejecuta el subconjunto autorizado de [pruebas y compilaciones](references/entorno.md). Usa la skill `meshbench` para Renode y QEMU. Reserva un directorio diferente para cada imagen. Si recompilas, vuelve a comparar el hash probado.
- Desde la raíz, tras cargar el entorno, recoge un informe por imagen. El argumento de placa es el nombre base sin calificadores. Usa `--experimental` únicamente cuando se espera una reserva de laboratorio.

```sh
python3 .agents/skills/bbs-beta/scripts/evidence.py nrf promicro_sx1262 "$LAB/sx" --experimental
python3 .agents/skills/bbs-beta/scripts/evidence.py esp32 heltec_wifi_lora32_v43 "$LAB/v43"
```

El script ejecuta el validador real del proyecto y emite JSON con hashes y configuración. Guarda la salida solo si termina con código cero. Registra el SHA de compilación por separado. El árbol actual puede haber avanzado desde la compilación.

- Revisa [los casos límite](references/almacenamiento.md) antes de cerrar capacidad, migración o reintentos. Un fallo de BBS debe permitir seguir administrando el repetidor.
- Contrasta las descargas de laboratorio con los patrones de descarga de la release y del instalador. Comprueba que `bbs-lab-*` quede fuera de `firmware-part-*`. Consulta [la guía de la comunidad](../../../docs/zephtacore/BBS_COMMUNITY_BETA.md) para recuperación, alcance y trazas.
- Informa por perfil del resultado, límite de flash, RAM, SHA probado, fallos y pruebas pendientes. Distingue los timeouts aislados de un pase completo. No presentes una emulación de RAK4631 como validación física de ProMicro.
