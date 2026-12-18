# Entorno y pruebas reproducibles

Desde el checkout de ZephtaCore, identifica la revisión de Zephyr antes de configurar.

```sh
git worktree list
git status -sb
sed -n '/name: zephyr$/,+3p' zephcore/west.yml
git -C zephyr rev-parse HEAD
git -C zephyr status --short
```

Si las revisiones difieren, comprueba los worktrees y las semillas disponibles. Un error de aplicación de `0001-lora-lr11xx-lr20xx-build.patch` puede indicar una revisión incorrecta. Evita editar la serie de parches o restaurar el árbol del usuario por ese síntoma. Sigue AGENTS.md para crear un checkout aislado si hace falta. Espera a que aparezca .west y comprueba la revisión otra vez. En un checkout separado solo se ven los cambios confirmados.

Usa un directorio nuevo por checkout, placa y rol. Cambiar de checkout reutilizando una carpeta de configuración incompleta puede producir `The source ... does not match` incluso con `--pristine`. No hagas checkout ni sobrescribas artefactos mientras se están usando. Guarda el SHA y el estado de Git junto a cada log.

```sh
source "$HOME/zephyr-seed/env.sh"
export LAB=$(mktemp -d /tmp/ztc-beta.XXXXXX)
git rev-parse HEAD > "$LAB/commit"
git status --short > "$LAB/status"
python3 zephcore/scripts/board_manifest.py check
python3 tests/unit/test_bbs_layout.py
python3 -m unittest discover -s tests/harness_tests
node --test tests/web/*.test.*
python3 tests/run.py run --sanitize
```

En macOS, si LeakSanitizer no está soportado, usa `ASAN_OPTIONS=detect_leaks=0` solo para el proceso de pruebas y declara esa limitación. Para tests de mapas se necesita intelhex. Si el runner supera 10 segundos por caso, revisa la carga, guarda la salida y repite individualmente cada ID con `python3 tests/run.py run --sanitize --case ID`. Conserva los valores fijados y los plazos del runner. No detengas simuladores de otras sesiones.

## Imágenes

Consulta la composición vigente con `python3 zephcore/scripts/board_manifest.py matrix nrf` y `matrix esp32`. Ejemplos de laboratorio para el entorno de este fork:

```sh
conf="boards/common/repeater.conf;boards/common/zephtacore.conf"
west build --pristine -b promicro_sx1262 zephcore -d "$LAB/sx" -- -DEXTRA_CONF_FILE="$conf;boards/common/bbs_lite.conf"
west build --pristine -b thinknode_m1 zephcore -d "$LAB/m1" -- -DEXTRA_CONF_FILE="$conf"
west build --pristine --sysbuild -b heltec_wifi_lora32_v43/esp32s3/procpu zephcore -d "$LAB/v43" -- -DEXTRA_CONF_FILE="$conf;boards/common/bbs_internal_16.conf"
```

Compara los dos ProMicro con y sin el fragmento Lite. Para ensayos de ESP32 con reserva, usa el par correcto de placa y fragmento. Los ejemplos históricos son xiao_esp32s3 con bbs_internal_4 y heltec_wifi_lora32_v3 con bbs_internal_8. Confirma la geometría y el perfil real en DTS y .config. ESP32 usa `zephcore/zephyr` bajo el directorio sysbuild. nRF usa `zephyr`. Para generar ZIP nRF el entorno debe detectar adafruit-nrfutil al configurar. Si falla, revisa el log de configuración antes de recompilar.

## Clientes

En el checkout de zephbbs-app lee su AGENTS.md, comprueba la revisión y ejecuta `bun exact.mjs --help` antes de usar Exact. `bun test` cubre lógica y terminal. `bun exact.mjs verify` cubre el cliente web. Si falla `cargo metadata --offline` por una dependencia ausente, comprueba el checkout de Exact y usa `cargo fetch --locked --manifest-path .exact/checkout/Cargo.toml` cuando esté permitida la descarga. Respeta un override EXACT existente. No regeneres el lockfile. Lee .exact/verify/web-findings.txt aunque verify salga con código cero. Distingue avisos de esquema de color, diferencias de estado al recargar la demo y fallos de los tests.
