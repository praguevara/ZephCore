# Plan de almacenamiento unificado, actualización segura y recuperación de ZephtaCore BBS

## Objetivo de la beta comunitaria

Completar el software BBS, incluida la optimización de capacidad, y todas las comprobaciones automatizables. La comunidad hará las pruebas físicas pendientes durante la beta. No se exige disponer de todas las placas antes de abrirla. El §8 distingue los requisitos de beta de los de promoción estable y prevalece sobre el calendario inicial.

## Candidato de software en codex/bbs-beta

El [informe de la beta](BBS_BETA_RESULTS.md) recoge la comprobación de la rama y los límites de la emulación. La [guía de pruebas físicas](BBS_COMMUNITY_BETA.md) acompaña al artefacto de laboratorio. No se ha promocionado ningún perfil nuevo ni cambiado la versión de distribución.

## Estado de partida tras la integración de 1.19.1-ztc.1

La prioridad sigue siendo que el repetidor conserve el servicio y pueda volver a actualizarse aunque pierda la BBS. Esta sección y el §8 actualizan la propuesta original de los §§1–7. Las referencias a `master` en 3ab96427 identifican la base histórica de compatibilidad.

**Alcance de la revisión.** En el remoto `fork`, `dev` apunta a 6e69dea9 y `master` a 607fec3b, etiquetado `1.19.1-ztc.1`. La diferencia entre ambos afecta solo a cuatro documentos del estudio de OTA por radio. La corrección 77bc4614 y los cambios posteriores de BBS están integrados. En zephbbs-app, `origin/dev` y la rama local `codex/bbs-review` coinciden en 129d9a9. Las propuestas locales sin seguimiento quedan fuera de esa comparación.

La revisión es estática. Los resultados de pruebas proceden del [registro de validación](BBS_STORAGE_VALIDATION.md), que incluye ejecuciones anteriores al sync 1.19.1. No acreditan por sí solos el binario final. El [seguimiento general](FOLLOW_UP_BACKLOG.md) y la [matriz de clientes](BBS_RELEASE_CHECK.md) aportan el detalle de laboratorio.

### Qué se puede dar por integrado

| Área | Evidencia y límites |
|---|---|
| R01. Reservas internas | V4.3 tiene `bbs_internal_16` en su manifiesto, con 4.800 KiB y activación manual en repetidor. BbsVolume.cpp comprueba imagen y límites. No identifica el bootloader instalado. Mantener el repetidor estándar en montaña. |
| R02 y R11. OTA y empaquetado | wifi_ota.c contrasta `ZTCOTA1:`, placa y tamaño del slot. Hay rechazo físico de una imagen V3 en V4.3. La marca no autentica al autor ni acredita todo el mapa. bbs_layout.py comprueba geometrías y formatos. Falta fijar la combinación histórica por placa. |
| R03–R05. Persistencia | Se retiró el borrado por cambio de rol. BbsStore distingue ausencia de error de E/S con probe. RepeaterBbs comprueba el volumen externo antes de persistir el reset. El montaje general de T24 requiere revisión independiente. |
| R06. Sincronización | La nueva identidad de publicación permite reincorporarse tras reset. V4.3 y M1 intercambiaron mensajes por LoRa y recuperaron dos publicaciones en 278 s. La vuelta de una tercera tardó 213 s. |
| R07–R09. Recuperación | Reparación conservadora de registros, control de duplicados, exclusión de mantenimiento y reserva en QSPI. Falta evidencia de cortes físicos y preservación de archivos ajenos en M1. |
| R10. Capacidad | Registros compactos, rotación por ocupación y pines. La RAM y el presupuesto de reescritura limitan la capacidad. V4.3 registra 4.096 entradas locales por tablón. La ventana compartida de 32 es independiente. |
| R12. Pruebas | El registro recoge 630 casos host, dos suites de mapas, 47 manifiestos, CI, QEMU, Renode y pruebas físicas. Asociar resultados al commit y perfil antes de extrapolarlos. |

### Funciones y clientes

- El firmware incluye tablones, correo, borrado de autor y avisos en Public con modos alternativos `off`, `daily` y `news`. Multimedia sigue fuera de distribución. Mantener la BBS desactivada por defecto y limitada a repetidores.
- En la app, c90791c, 26efad4 y 129d9a9 cubren descubrimiento, selección de BBS, salas y vecinos por protocolo. fe364c9 añade un reintento de lectura en la sesión. La paridad completa y la recuperación de rutas requieren comprobación por interfaz.
- Usar T1000-E como Companion en el banco. La M1 tiene evidencia de BBS completa en QSPI provisionada. Verificar cada placa con flash externa compatible antes de extender ese resultado.

## 1. Objetivo y prioridades

Rediseñar el almacenamiento de la BBS para aprovechar al máximo la capacidad de cada placa, manteniendo la compatibilidad con los dispositivos desplegados y simplificando la distribución de firmware.

El orden de prioridades será:

1. **Garantizar que el repetidor siga funcionando después de cualquier actualización compatible.**
2. Conservar identidad, configuración, permisos, contactos y emparejamientos.
3. Mantener la capacidad de realizar futuras actualizaciones OTA.
4. Distribuir una única imagen por placa y rol.
5. Maximizar el almacenamiento disponible para la BBS.
6. Conservar los mensajes siempre que sea posible.
7. Permitir la recuperación remota de una BBS dañada.

Se acepta la pérdida excepcional de datos de la BBS durante una actualización. Cualquier fallo de almacenamiento de la BBS deberá quedar aislado del funcionamiento principal del nodo.

## 2. Arquitectura de almacenamiento

### 2.1. Recuperar la compatibilidad con la última release

Tomar como referencia inmutable los mapas de particiones publicados en `1.19.0-ztc.1`, correspondiente a `master` en `3ab96427`.

- Restaurar las particiones originales de la Heltec V4.3.
- Mantener las direcciones originales de aplicación, OTA, NVS, LittleFS y bootloader en todas las placas.
- Eliminar la dependencia del perfil experimental que modifica el mapa de aplicación de BBS Lite cuando exista una alternativa validada.
- Mantener las particiones compartidas entre aplicación y MCUboot.
- Registrar en un ADR las garantías de compatibilidad y las condiciones de utilización de almacenamiento adicional.

La selección de capacidades se realizará mediante devicetree y Kconfig, siguiendo las reglas del proyecto.

### 2.2. Perfiles de almacenamiento

| Perfil | Capacidad disponible | Funcionalidad |
|---|---|---|
| Sin almacenamiento seguro | Insuficiente o sin validar | Repetidor convencional |
| Lite | Flash interna limitada | Tablones y correo |
| Completo interno | Flash interna ampliada | BBS completa |
| Completo externo | QSPI/SPI NOR disponible | BBS completa |

La BBS estará disponible exclusivamente en repetidores. Permanecerá desactivada inicialmente y se activará mediante `mc.bbs.enable on`.

El firmware seleccionará automáticamente el perfil compatible durante la compilación, evitando variantes adicionales cuando sea posible.

### 2.3. Heltec V4.3 y ESP32 de 16 MiB

Será la primera plataforma que se utilizará para validar la arquitectura.

Recuperar el mapa histórico de la V4.3.

| Región | Inicio | Tamaño |
|---|---|---:|
| MCUboot | `0x000000` | 64 KiB |
| Slot primario | `0x010000` | 7.77 MiB |
| Slot secundario | `0x7D6000` | 7.77 MiB |
| NVS | `0xF9C000` | 16 KiB |
| LittleFS | `0xFA0000` | 384 KiB |

Investigar y validar una reserva para almacenamiento BBS dentro de la parte libre del slot primario.

El MCUboot fijado actualmente por el proyecto utiliza `MCUBOOT_OVERWRITE_ONLY_FAST`, que durante la actualización ordinaria borra los sectores necesarios para instalar la imagen y los sectores finales de metadatos.

Distribución lógica propuesta:

```text
┌─────────────────────────────────────┐
│ MCUboot histórico                   │
├─────────────────────────────────────┤
│ Slot primario histórico             │
│                                     │
│   Aplicación y crecimiento   3 MiB  │
│   Almacenamiento BBS        ~4,7 MiB│
│   Reserva para MCUboot              │
│                                     │
├─────────────────────────────────────┤
│ Slot secundario histórico           │
├─────────────────────────────────────┤
│ NVS                                 │
├─────────────────────────────────────┤
│ LittleFS del sistema                │
└─────────────────────────────────────┘
```

La implementación deberá:

- Limitar el enlazado del firmware con BBS a la región asignada.
- Calcular el espacio de metadatos de MCUboot según su configuración real.
- Reservar sectores completos de borrado y alineación.
- Considerar cabeceras, firma, TLV, relleno y demás componentes de la imagen instalada.
- Exponer la reserva mediante un dispositivo de bloques limitado estrictamente a los sectores autorizados.
- Mantener intactas las áreas OTA históricas que esperan los bootloaders existentes.
- Impedir escrituras BBS durante cualquier actualización.
- Verificar que todas las operaciones de montaje, borrado y formateo respetan esos límites.

**Esta estrategia queda condicionada a demostrar que las operaciones de la BBS nunca pueden dañar la aplicación ni los metadatos de MCUboot.** Que una actualización pueda destruir mensajes es aceptable. Que la BBS pueda impedir un arranque es motivo para descartar la estrategia.

### 2.4. ESP32 de 4 y 8 MiB

Aplicar la misma metodología una vez validada en la V4.3.

| Familia | Slot histórico aproximado | Objetivo inicial BBS |
|---|---:|---:|
| ESP32-C3/C6 4 MiB | 1.78 MiB | 128–256 KiB |
| ESP32-S3 4 MiB | 1.77 MiB | 128–256 KiB |
| ESP32-S3 8 MiB | 3.77 MiB | 1.5–1.7 MiB |
| ESP32-S3 16 MiB | 7.77 MiB | 4.7 MiB |

Son objetivos sujetos a mediciones reales de firmware, RAM y sectores disponibles.

Para las placas de 4 MiB se dará prioridad al margen de crecimiento del firmware. Si resulta insuficiente, seguirán distribuyéndose como repetidores convencionales.

### 2.5. nRF52840 con QSPI o SPI NOR

Mantener la implementación de almacenamiento externo introducida en `dev`.

- Utilizar `/ext/bbs`.
- Conservar el mapa interno original.
- Detectar la capacidad mediante el volumen externo habilitado en devicetree.
- Montar el volumen únicamente cuando sea necesario.
- Respetar los datos existentes del Companion y de otras funcionalidades.
- Reservar espacio libre para los demás consumidores del volumen.
- Desmontar y apagar correctamente el almacenamiento cuando corresponda.
- Evitar cualquier formateo automático de un volumen externo compartido.

La BBS completa se compilará en repetidores con almacenamiento externo compatible y recursos suficientes.

### 2.6. nRF52840 sin QSPI, especialmente ProMicro

Mantener las direcciones históricas de SoftDevice, aplicación, NVS, LittleFS y bootloader.

Evaluar una reserva lógica al final de la región de aplicación, protegida por el linker y comprobada durante la generación de los artefactos.

Distribución objetivo para ProMicro SD v6:

```text
0x00000 ┌──────────────────────────┐
        │ SoftDevice              │
0x26000 ├──────────────────────────┤
        │ Aplicación      520 KiB │
0xA8000 ├──────────────────────────┤
        │ BBS Lite        160 KiB │
0xD0000 ├──────────────────────────┤
        │ NVS              16 KiB │
0xD4000 ├──────────────────────────┤
        │ LittleFS        128 KiB │
0xF4000 ├──────────────────────────┤
        │ Bootloader       48 KiB │
0x100000└──────────────────────────┘
```

Se tendrá en cuenta el diferente inicio de aplicación de SoftDevice v7.

Las compilaciones experimentales existentes proporcionan estas referencias:

| Repetidor | Firmware Lite | Margen con reserva de 160 KiB |
|---|---:|---:|
| ProMicro SX1262 | 409 KiB | 111 KiB |
| ProMicro LR2021 | 382.25 KiB | 137.75 KiB |

Antes de incorporar Lite a las releases oficiales:

- Medir todas las imágenes de Companion y repetidor.
- Verificar los paquetes UF2, HEX y DFU ZIP.
- Identificar las versiones reales de bootloader desplegadas.
- Comprobar Adafruit DFU single-bank, dual-bank y GDFU.
- Revisar las zonas temporales utilizadas durante la actualización.
- Confirmar que el firmware nuevo conserva la capacidad de actualizarse nuevamente.
- Verificar que la reserva nunca contiene datos necesarios para el arranque o para completar una actualización pendiente.

**Las ProMicro continuarán con el firmware convencional mientras estas verificaciones estén pendientes.** La protección de los repetidores de montaña tiene prioridad sobre la disponibilidad de Lite.

### 2.7. Alternativa si las reservas internas resultan inseguras

Si alguna arquitectura impide garantizar la integridad del nodo:

1. Mantener el firmware histórico compatible como distribución principal.
2. Desactivar la BBS interna en esa familia.
3. Conservar el código y los perfiles experimentales para investigación.
4. Para la V4.3, preparar como alternativa una distribución ampliada con dos slots de 3 MiB y aproximadamente 9.55 MiB de almacenamiento independiente.
5. Someter la distribución ampliada y su migración USB a una decisión específica antes de publicarla.

Se evitará introducir detección dinámica de bootloaders y mapas alternativos mientras exista una solución más sencilla y verificable.

## 3. Funcionamiento y recuperación de la BBS

### 3.1. Aislamiento del repetidor

Separar el ciclo de vida de la BBS del arranque principal del repetidor.

El montaje actual de `/bbs` mediante `automount` deberá sustituirse por montaje explícito bajo demanda y sin formateo automático.

Secuencia de arranque:

```mermaid
flowchart TD
    A[Arranque del nodo] --> B[Inicializar identidad y configuración]
    B --> C[Iniciar repetidor y administración]
    C --> D{BBS activada}
    D -- No --> E[Funcionamiento normal]
    D -- Sí --> F[Validar región de almacenamiento]
    F --> G{Región segura}
    G -- No --> H[Registrar error y desactivar BBS]
    G -- Sí --> I[Montar sin formatear]
    I --> J{Datos válidos}
    J -- Sí --> K[Iniciar BBS]
    J -- No --> L[Recuperación conservadora]
    L --> M{Recuperación correcta}
    M -- Sí --> K
    M -- No --> H
    H --> E
    K --> E
```

Requisitos:

- El repetidor deberá poder recibir comandos administrativos aunque falle la BBS.
- Una BBS desactivada evitará montar su almacenamiento dedicado.
- Los fallos de almacenamiento carecerán de capacidad para provocar bucles de reinicio.
- Las tareas de mantenimiento se ejecutarán de forma acotada para mantener la atención a la radio.
- La recuperación respetará el modelo de ejecución del proyecto y evitará trabajo bloqueante prolongado en el hilo principal.
- Los fallos conservarán un diagnóstico consultable remotamente.
- La preferencia de activación y el estado operativo se mostrarán por separado.

### 3.2. Nuevos comandos administrativos

Incorporar los siguientes comandos al sistema existente de administración del repetidor.

| Comando | Función |
|---|---|
| `mc.bbs.status` | Consultar disponibilidad, estado y diagnóstico |
| `mc.bbs.repair` | Intentar recuperar datos válidos |
| `mc.bbs.reset` | Mostrar las consecuencias y la orden de confirmación |
| `mc.bbs.reset confirm` | Restablecer el almacenamiento de la BBS |
| `mc.bbs.enable on` | Activar o volver a iniciar la BBS |
| `mc.bbs.enable off` | Detener la BBS y liberar sus recursos |

Mantener los comandos existentes, incluido `mc.bbs.stats`.

Los comandos destructivos y de mantenimiento estarán restringidos a administradores autorizados del repetidor y disponibles mediante los canales administrativos existentes.

### 3.3. Diagnóstico

`mc.bbs.status` deberá funcionar incluso cuando el volumen esté dañado o no se haya podido montar.

Información disponible:

- Perfil de BBS.
- Estado configurado y operativo.
- Tipo de almacenamiento.
- Capacidad total, utilizada y disponible cuando pueda determinarse.
- Umbral de rotación.
- Último error.
- Estado de reparación o restablecimiento.
- Acción de recuperación recomendada cuando corresponda.

Ejemplo orientativo:

```text
BBS: disabled
Profile: full
Storage: internal
Capacity: 4812 KiB
State: corrupted
Error: invalid board index
Action: mc.bbs.repair
```

Las respuestas respetarán el tamaño máximo de los comandos remotos, utilizando respuestas compactas o paginadas según los mecanismos existentes.

### 3.4. Reparación conservadora

`mc.bbs.repair` realizará una recuperación limitada al almacenamiento autorizado de la BBS.

- Comprobar el montaje del volumen.
- Validar cabeceras, longitudes y límites de los registros.
- Reconstruir índices a partir de registros verificables.
- Recuperar archivos temporales válidos de escrituras interrumpidas.
- Conservar mensajes, autores, permisos y registros fijados que puedan validarse.
- Preservar el estado de sincronización únicamente cuando sea coherente.
- Informar de los registros recuperados y de los que no han podido recuperarse.

Se utilizarán escrituras temporales y sustitución atómica cuando exista espacio suficiente.

Si el formato de un archivo impide distinguir registros válidos de datos corruptos, se conservará el original dañado y se ofrecerá el restablecimiento manual.

La reparación automática al arrancar quedará limitada a operaciones inequívocas y seguras. Las recuperaciones costosas o con pérdida de información requerirán una orden administrativa.

### 3.5. Restablecimiento completo

`mc.bbs.reset confirm` deberá funcionar incluso cuando la BBS no consiga arrancar.

Secuencia:

1. Verificar permisos administrativos.
2. Comprobar que no existe una actualización en curso.
3. Detener sesiones, anuncios, sincronización y escrituras pendientes.
4. Revalidar los límites del almacenamiento.
5. Persistir la desactivación de la BBS.
6. Limpiar exclusivamente los datos pertenecientes a la BBS.
7. Crear o preparar una estructura limpia.
8. Dejar la BBS desactivada hasta su próxima activación.
9. Devolver el resultado de la operación.

Tratamiento según almacenamiento:

| Almacenamiento | Operación |
|---|---|
| Volumen dedicado y validado | Reinicialización exclusiva del volumen |
| QSPI compartida | Eliminación exclusiva de `/ext/bbs` |
| QSPI compartida imposible de montar | Informar del fallo y requerir mantenimiento independiente |
| Región desconocida o incompatible | Rechazar cualquier escritura |

Se conservarán la identidad principal, la identidad secundaria de la BBS almacenada en el sistema, las preferencias, la configuración de acceso, las claves, los permisos administrativos del repetidor y los emparejamientos.

Se eliminarán los mensajes, correo, usuarios propios de la BBS, índices, tablones personalizados y estado local de sincronización.

Después de restablecer una BBS sincronizada se impedirá reutilizar identificadores de publicaciones que puedan entrar en conflicto con registros remotos. Se mantendrá la sincronización suspendida hasta disponer de una secuencia válida o de un procedimiento de resincronización compatible con el protocolo existente.

Las operaciones deberán poder repetirse después de una interrupción de alimentación sin afectar al almacenamiento del sistema.

## 4. Capacidad dinámica y perfiles funcionales

### 4.1. BBS Lite

Simplificar el perfil experimental para dedicar los recursos disponibles a las funciones principales.

Incluir:

- Tablones.
- Lectura y publicación.
- Eliminación de publicaciones propias.
- Mensajes fijados.
- Correo privado.
- Gestión esencial de usuarios y acceso.
- Descubrimiento.
- Administración y recuperación.

Excluir del perfil Lite:

- Multimedia.
- Juegos.
- Encuestas.
- Muro.
- Boletines adicionales.
- Feeds.
- Sincronización entre BBS.
- Funcionalidades complementarias que consuman RAM o flash de forma significativa.

Evaluar mediante mediciones qué recursos se liberan y destinarlos al almacenamiento de mensajes.

### 4.2. BBS completa

Mantener las funcionalidades integradas en `dev`, incluyendo sincronización, anuncios configurables, tablones compartidos, correo y mensajes fijados.

Multimedia continuará aparcada, con su código conservado y excluido de las compilaciones de distribución.

### 4.3. Almacenamiento compacto

Conservar la implementación de registros de longitud variable para mensajes y correo.

- Evitar reservar el tamaño máximo para cada mensaje.
- Leer los archivos por bloques.
- Mantener en RAM únicamente los índices y estructuras necesarios.
- Evitar cargar tablones completos en memoria.
- Mantener una memoria de trabajo acotada.
- Medir la fragmentación y el coste de las operaciones de compactación.

Revisar los límites de índices para que las placas con varios megabytes puedan aprovechar su almacenamiento.

Los límites fijos que sean necesarios por razones de RAM o protocolo deberán estar documentados y mostrarse en el diagnóstico.

### 4.4. Rotación dinámica

Mantener el umbral inicial del 90 % sobre la capacidad utilizable, descontando previamente las reservas necesarias.

La rotación seguirá este orden:

1. Detectar falta de espacio para una escritura segura.
2. Identificar las publicaciones antiguas susceptibles de eliminación.
3. Excluir mensajes fijados.
4. Respetar las restricciones de sincronización y registros de retirada.
5. Liberar espacio suficiente para la operación y sus archivos temporales.
6. Rechazar la publicación si resulta imposible liberar espacio de forma segura.

En almacenamiento compartido se incluirá el consumo de los demás servicios al calcular la capacidad disponible.

El correo privado conservará su política de privacidad y retención independiente. La rotación de tablones evitará eliminar correo privado.

## 5. Seguridad de las actualizaciones

### 5.1. Comprobaciones durante la compilación

Introducir controles automáticos en CI para:

- Comparar las regiones esenciales con la referencia histórica.
- Detectar cambios de direcciones de arranque, almacenamiento, NVS y slots OTA.
- Verificar que MCUboot y aplicación comparten los mapas esperados.
- Comprobar que las imágenes firmadas caben dentro del espacio permitido.
- Analizar las direcciones efectivas de los archivos HEX y UF2.
- Comprobar los paquetes DFU ZIP y sus requisitos de SoftDevice.
- Verificar la alineación con los sectores físicos de borrado.
- Impedir la publicación de un firmware con solapamientos peligrosos.
- Registrar el consumo de flash y RAM por placa y rol.

Los cambios futuros de mapa requerirán una decisión de arquitectura explícita.

### 5.2. Comprobaciones durante la actualización

En los actualizadores controlados por ZephtaCore:

- Detener ordenadamente la BBS antes de iniciar la actualización.
- Impedir operaciones simultáneas de reparación, restablecimiento y OTA.
- Comprobar los límites de la imagen recibida.
- Verificar la compatibilidad de placa y formato mediante los mecanismos disponibles.
- Conservar las validaciones propias del bootloader.
- Restaurar el servicio cuando una actualización se cancele sin reiniciar.

En nRF52, donde el control pasa al bootloader instalado, las garantías se establecerán mediante los formatos publicados, las comprobaciones de compilación y la validación de los bootloaders reales.

### 5.3. Comprobaciones durante el arranque

Antes de permitir cualquier escritura de la BBS:

- Verificar la geometría del dispositivo de almacenamiento.
- Verificar los límites de la región autorizada.
- Confirmar que la imagen activa y sus metadatos quedan fuera de esa región.
- Comprobar que el almacenamiento corresponde al perfil esperado.
- Rechazar la inicialización si se detecta una incompatibilidad.

Ante cualquier duda sobre la integridad de la reserva, la BBS quedará inactiva y el repetidor continuará funcionando.

### 5.4. Placas con el mapa experimental de dev

Identificar las V4.3 que hayan recibido el MCUboot experimental con slot secundario en `0x5D0000`.

Estas instalaciones necesitarán una restauración controlada por USB al mapa histórico antes de utilizar las nuevas actualizaciones OTA convencionales, salvo que se demuestre una transición alternativa segura.

Documentar el procedimiento y distinguir claramente los artefactos experimentales anteriores.

## 6. Plan de validación

### 6.1. Pruebas automáticas de software

Añadir pruebas de host para:

- Arranque con BBS desactivada.
- Fallos de montaje.
- Volumen vacío, corrupto, lleno y de solo lectura.
- Archivos truncados.
- Cabeceras y longitudes inválidas.
- Índices dañados.
- Recuperación de escrituras interrumpidas.
- Publicaciones fijadas durante la rotación.
- Falta de espacio durante una compactación.
- Intentos de acceso fuera de la región permitida.
- Reparación parcial.
- Restablecimiento repetido o interrumpido.
- Mantenimiento de permisos administrativos.
- Exclusión mutua entre OTA y operaciones BBS.
- Reconexión y sincronización tras una recuperación.
- Conservación de la identidad del repetidor y de la BBS.

Ejecutar la batería completa con sanitizadores y mantener los casos de regresión existentes.

### 6.2. Matriz de hardware

| Prioridad | Placa | Validación principal |
|---|---|---|
| P0 | Heltec V4.3 | MCUboot histórico, almacenamiento interno y OTA |
| P0 | ProMicro SX1262 | Compatibilidad con repetidores desplegados |
| P0 | ThinkNode M1 | QSPI, recuperación y persistencia |
| P1 | ProMicro LR2021 | Lite y compatibilidad del bootloader |
| P1 | RAK4631 | SD v7 y actualización DFU |
| P1 | ESP32-S3 8 MiB | Reserva interna y OTA |
| P1 | ESP32 4 MiB | Margen de firmware y viabilidad de Lite |
| P1 | T1000-E | Companion y acceso a BBS |
| P2 | Segunda V4.3 | Sincronización y recuperación entre servidores |

Utilizar placas de laboratorio para las pruebas destructivas y de interrupción de alimentación.

### 6.3. Transiciones obligatorias

| Origen | Destino | Resultado exigido |
|---|---|---|
| Última release | Nueva release | Arranque y configuración conservados |
| Nueva release | Nueva release posterior | OTA operativa nuevamente |
| Nueva release con BBS | Nueva release con BBS | Repetidor operativo y evaluación de persistencia |
| BBS activada | BBS desactivada | Funcionamiento normal |
| BBS corrupta | Nueva release | Administración y repetición disponibles |
| BBS corrupta | Reparación | Recuperación segura o diagnóstico |
| BBS corrupta | Restablecimiento | BBS limpia y repetidor operativo |
| Repetidor | Companion | Arranque y protección de datos esenciales |
| Companion | Repetidor | Arranque y activación controlada |
| Nueva release | Release histórica compatible | Arranque y evaluación de datos BBS |

Repetir utilizando UF2, DFU BLE, GDFU, WiFi OTA, BLE OTA y Web Flasher según los métodos soportados por cada dispositivo.

### 6.4. Interrupciones y fallos

Probar en laboratorio:

- Corte de alimentación durante publicación.
- Corte durante compactación.
- Corte durante reparación.
- Corte durante restablecimiento.
- Interrupción de transferencia OTA.
- Reinicio después de una actualización incompleta.
- Corrupción deliberada de sectores pertenecientes exclusivamente a la BBS.
- Agotamiento de almacenamiento con todos los mensajes fijados.
- Actualización con una imagen cuyo tamaño se aproxime al límite autorizado.

Registrar las limitaciones inherentes de los bootloaders existentes, especialmente las actualizaciones single-bank y el modo overwrite-only de MCUboot. La validación deberá distinguir los riesgos históricos del mecanismo de actualización de los introducidos por la BBS.

### 6.5. Mediciones

Recoger por placa y perfil:

| Métrica | Finalidad |
|---|---|
| Flash ocupada por firmware firmado | Determinar el margen real |
| RAM estática | Detectar regresiones |
| Máximo de pila por hilo | Verificar estabilidad |
| Almacenamiento utilizable | Establecer capacidad real |
| Mensajes de 40, 100 y 200 caracteres | Medir eficiencia |
| Tiempo de montaje | Evaluar impacto en arranque |
| Tiempo de publicación y compactación | Evaluar impacto en la radio |
| Memoria durante sincronización | Validar límites |
| Consumo con BBS desactivada | Detectar recursos innecesarios |
| Escrituras y borrados | Evaluar desgaste de flash |

Publicar los resultados en una tabla de capacidades reales por placa.

## 7. Orden de implementación e integración en dev

Trabajar de forma individual, con cambios pequeños y revisados. Integrar cada bloque terminado en `dev` y eliminar sus ramas cuando se haya comprobado la integración.

| Fase | Trabajo | Condición de cierre |
|---|---|---|
| 1 | Auditoría final de mapas y bootloaders | Referencia histórica documentada |
| 2 | Restaurar mapa V4.3 y controles de CI | Compatibilidad de particiones recuperada |
| 3 | Aislar el ciclo de vida de BBS | Repetidor operativo con almacenamiento dañado |
| 4 | Diagnóstico, reparación y reset | Recuperación administrativa probada |
| 5 | Arquitectura de reservas internas | Límites y aislamiento verificados por software |
| 6 | Implementación V4.3 | Compilación y pruebas de almacenamiento superadas |
| 7 | Simplificación de Lite | Recursos medidos y funciones esenciales disponibles |
| 8 | ProMicro y demás nRF | Artefactos y rutas de actualización revisados |
| 9 | ESP32 de 4 y 8 MiB | Perfil establecido según capacidad |
| 10 | Capacidad dinámica y optimización | Aprovechamiento real del almacenamiento |
| 11 | Validación completa de software | CI, compilaciones y documentación terminadas |
| 12 | Pruebas físicas agrupadas | Matriz de actualización y recuperación superada |
| 13 | Preparación de release | Aprobación de resultados y publicación |

Se agruparán las pruebas físicas para reducir flasheos innecesarios. Las transiciones necesarias para verificar OTA, recuperación y compatibilidad se mantendrán.

Los cambios experimentales pendientes de validación permanecerán protegidos por configuración y excluidos de las releases oficiales.

## 8. Trabajo restante por orden de riesgo

### Avances en la rama

- [x] Paginar las claves de los tablones mediante lecturas del archivo compacto. Los tamaños 160, 2.048 y 4.096 describen ventanas de RAM. Mantener el límite de bytes que permite una sustitución atómica y la ventana independiente de sync. Verificar navegación, borrado, pines, rotación y reparación con más de dos ventanas.
- [x] Rechazar la geometría histórica de otra placa, incluidos intercambios que serían válidos según los límites globales. Impedir que un error de lectura durante repair recorte el archivo confirmado.
- [x] Separar los artefactos ProMicro experimentales del instalador en el workflow. Adjuntar instrucciones y hashes. Verificar la ejecución real en CI antes de publicar.
- [x] Documentar cómo repetir el trabajo en las skills de repositorio bbs-beta y meshbench.

### Antes de abrir la beta

- [ ] Revisar el diff final con dev y resolver los hallazgos que afecten a integridad o disponibilidad. Confirmar la versión candidata antes de crear una prerelease.
- [ ] Ejecutar sobre el commit candidato las pruebas host, mapas negativos por placa, builds de cada perfil ofrecido y simulaciones disponibles. Archivar SHA, resultados y límites. Antes de distribuir, resolver cualquier fallo reproducible de arranque, aislamiento, identidad o actualización. Excluir el perfil afectado si queda sin resolver.
- [ ] Separar descargas experimentales de las estándar, sin selección automática de Lite. Publicar por placa el rol, tamaño de flash, bootloader conocido, hash del artefacto, límites de la prueba, copia de seguridad y procedimiento de recuperación local. No ofrecer perfiles sin vía de recuperación documentada.

**Qué se emuló.** Renode ejecutó Lite sobre RAK4631 con 160 KiB y cubrió volumen virgen, reset, arranque, exclusión de sync y rotación de 140 a 134 posts. ProMicro SX1262 tiene evidencia de compilación y empaquetado. Sigue sin acreditarse el comportamiento de los bootloaders reales de ProMicro SX1262 y LR2021. QEMU cubrió MCUboot de V4.3 con flash de 16 MiB, con limitaciones de consola, PSRAM y Wi-Fi. Las evidencias físicas V4.3 y M1 siguen siendo útiles.

### Durante la beta y antes de promocionar cada perfil

La comunidad cubre los pasos físicos de P0–P2 en placas accesibles y recuperables por cable. Excluir repetidores de montaña y nodos de los que dependa la red. Reservar cortes de alimentación para equipos de laboratorio prescindibles. Registrar placa, revisión, bootloader, firmware de partida y destino, transporte, hashes, resultado y logs sin claves. Ante pérdida de identidad, arranque o acceso administrativo, detener la distribución del perfil afectado, reproducir y corregir antes de promocionarlo. La ausencia de informes no acredita compatibilidad.

### P0. Proteger los repetidores desplegados

1. **ProMicro SX1262 y LR2021.** Inventariar Adafruit DFU single-bank, dual-bank y GDFU en unidades de banco equivalentes. Documentar áreas temporales, SoftDevice y retorno a una imagen que supere 0xa8000. Hacer dos OTA consecutivas y comprobar identidad, ACL, radio y administración tras cada arranque. El CI genera UF2 y ZIP experimentales separados para SX1262. Mantenerlos fuera del canal normal y comprobar que el instalador nunca los seleccione automáticamente.
2. **Mapa por placa.** Comparar DTS final y artefactos con 3ab96427 para cada destino. Añadir casos negativos de intercambio entre geometrías válidas de distintas placas, con FWID coherente pero equivocado en nRF. Exigir rechazo aunque aplicación y MCUboot coincidan entre sí. Revisar por separado BLE, DFU y cargadores antiguos que no ejecutan el filtro HTTP.
3. **V4.3.** Identificar qué transiciones se hicieron por USB, MCUboot simulado y HTTP real. Completar solo los huecos de la secuencia estable histórica → candidata → segunda OTA compatible sin cable. Registrar hashes y versiones, verificar que una BBS dañada deja operativo el repetidor y que un administrador puede recuperarla. Mantener ESP32 de 4 y 8 MiB en perfil convencional hasta validar cada reserva.

### P1. Cerrar la evidencia de uso real

- [ ] Relacionar CI y artefactos finales con el SHA candidato y comparar con 607fec3b. Confirmar tamaños, manifiestos, límites, compatibilidad del rol y distribución de cada perfil. Reutilizar resultados válidos para reducir flasheos.
- [ ] M1 de laboratorio con archivo testigo fuera de /ext/bbs. Simular montaje fallido y cortar alimentación en reparación, reset y compactación. Verificar testigo, identidad, preferencias, reanudación segura y radio. Estas pruebas destructivas quedaron para después de la publicación.
- [ ] Dos repetidores y T1000-E. Probar terminal, web, móvil y módem. Cubrir selección inicial de placa y BBS, cambio visible, descubrimiento, vecinos separados, sala, correo, permisos de borrado y avisos sin contenido privado. Comprobar retención de ZBBS y rooms antes y después de 72 h bajo presión de contactos.
- [ ] Interrumpir una ruta y ofrecer otra mejor. Comparar consultas, publicaciones, borrado y correo con privados y salas. Perder la respuesta tras aceptar una escritura debe dejar un único resultado. Verificar remitente y aislamiento entre sesiones.
- [ ] Verificar sync con 2–4 nodos, partición y reunión, revocación y ventana 31/32/33. Documentar cualquier límite de convergencia. Separar errores del simulador de fallos físicos.
- [ ] Conservar la evidencia host de rotación y pines. Si se requiere cierre físico al 90 %, usar una unidad de banco y medir escrituras. Medir corriente real con BBS apagada y activa. Ya constan picos de pila y despertares en V4.3.

### P2. Capacidad y trabajo independiente

- Medir mensajes cortos y largos hasta el primer límite en Lite, QSPI y V4.3. Medir la latencia de páginas profundas y el desgaste en hardware. La paginación ya usa el archivo compacto sin escribir índices adicionales. Mantener separada la decisión sobre ampliar la ventana de sync.
- El sync integrado corresponde a ZephCore 1.19.1. Tratar 1.19.3, radio Meshtastic, LR11xx/LR2021 y OTA por radio en trabajos separados. El estudio de radio de dev no constituye una implementación.
- Reconciliar T20–T26 y L30 con el código posterior al sync. Revisar conectividad y TLS, entropía, NodeInfo, reloj, montaje general, drivers, CI y cobertura de CLI, incluido repeatAck y handleCmdRunCliCommand. No deducir su cierre del merge de BBS.
