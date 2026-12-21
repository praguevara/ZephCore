# Sincronización entre BBS sobre LoRa

Documentación técnica del protocolo de sincronización entre repetidores BBS de ZephtaCore, implementada en [RepeaterBbsSync.cpp](../../zephcore/app/RepeaterBbsSync.cpp) y [BbsSync.h](../../zephcore/helpers/bbs/BbsSync.h).

---

## 1. Modelo general

La sincronización entre BBS sigue un modelo **peer-to-peer por extracción (*pull* / anti-entropía)** y **por tablón compartido**. No utiliza *push* inmediato ni difusión ciega a toda la malla.

- Cada nodo solo intercambia datos con **pares autorizados explícitamente** (`mc.bbs.sync.peer.add`), configurables hasta un máximo de **4 enlaces par-tablón** (`bbs::SYNC_LINKS`).
- Cada enlace asocia una **clave pública BBS remota** con un **tablón compartido local** identificado por un **ID de 128 bits** (`bbs::SHARED_ID_SIZE`).
- Los tablones compartidos se asignan a partir del identificador local `#128` para distinguirlos de los tablones locales (`1..4`).

### Qué se sincroniza y qué no

| Incluido en la sincronización | Excluido (estrictamente local) |
|---|---|
| Publicaciones de tablones compartidos (ventana de los **32** registros más recientes, `bbs::SHARED_POSTS`) | Correo privado |
| Retiradas de autor (*tombstones*, [ztc ADR 0041](../adr/ztc/0041-bbs-shared-withdrawal.md)) | Usuarios y permisos de acceso |
| Alias visible, texto UTF-8 válido y marca temporal de cada publicación | Tablones locales (`1..4`), muro, encuestas y juegos |
| | Ocultación local por moderación de SysOp |

---

## 2. Seguridad, identidad y claves de publicación

- **Identidad secundaria dedicada:** cada BBS genera su propia identidad criptográfica independiente de la identidad de radio del repetidor (`mc.bbs.sync.key`, `_bbs_id`).
- **Secreto compartido y cifrado:** para cada par válido (`_bbs_id.calcSharedSecret(link.secret, key)`), las tramas viajan dentro de un datagrama MeshCore cifrado (`PAYLOAD_TYPE_REQ` o `PAYLOAD_TYPE_RESPONSE`).
- **Autenticación e integridad (HMAC):** cada trama incluye una etiqueta **HMAC-SHA256 truncada a 16 bytes** (`TAG = 16`) calculada sobre el dominio `"ZephtaCore/BBS-sync/v1"`, tipo de paquete, clave pública origen, clave pública destino, cabecera y cuerpo.
- **Anti-replay:** cada petición incluye un **nonce aleatorio de 7 bytes** (distinto de cero). Los nodos recuerdan el último `nonce` procesado por enlace (`last_rx_nonce`) para evitar duplicar respuestas.
- **Clave única de publicación (`SharedKey` = 40 B):** cada entrada compartida se identifica por `(counter: uint64_t, origin: uint8_t[32])`.
- **Reincorporación segura tras `mc.bbs.reset confirm` (R06):** el campo `origin` de las publicaciones nuevas se mantiene separado de la identidad de radio del nodo, evitando colisiones de identificadores con copias antiguas que aún conserven otros pares cuando un nodo restablece su BBS y vuelve a unirse con `mc.bbs.sync.board.join`.

---

## 3. Protocolo `ZS` v1 paso a paso

Formato binario de trama (`bbs::sync::FRAME = 140 B`):

- **Cabecera (`HEADER = 28 B`):** magic `'Z'`, `'S'`, versión `1`, operación `Op` (`1..5`), longitud útil `length` (`0..96`), `nonce` (7 B) e ID de tablón compartido (16 B).
- **Cuerpo (`MAX_BODY = 96 B`):** carga útil específica de cada operación.
- **Etiqueta (`TAG = 16 B`):** HMAC-SHA256.

Secuencia de intercambio para cada enlace:

1. **`Discover` (`ROUTE_TYPE_FLOOD` / `TRANSPORT_FLOOD`) → `Route` (`ROUTE_TYPE_DIRECT`)**
   - Si el nodo iniciador no conoce ruta directa (`path_len == OUT_PATH_UNKNOWN`), envía un `Discover` en *flood*.
   - El par responde con `Route` en **directo** devolviendo la lista inversa de saltos recorridos. A partir de ese instante, la ruta se comparte entre todos los enlaces que apuntan a la misma identidad remota y **todo el tráfico posterior viaja en `ROUTE_TYPE_DIRECT`**.
   - Al recibir un `Discover` de un par, cualquier petición activa hacia esa misma identidad (`Discover`, `Summary`, `Page` o `Post`) se descarta y su *pull* se reinicia desde `Summary` con el estado de paginación y fragmentos a cero, para que su *timeout* no borre la ruta recién aprendida.
2. **`Summary` (directo)**
   - El iniciador solicita el **resumen SHA-256 (16 B)** de la lista canónica descendente de claves (`SharedKey`) del tablón.
   - Si el resumen coincide con el local, **el ciclo termina inmediatamente (`ok`, sin transferir publicaciones)**.
3. **`Page` (directo)**
   - Si los resúmenes difieren, el iniciador pide páginas de claves en orden descendente usando un cursor (`PAGE_KEYS = 2` claves por trama) y marca en una máscara de bits (`wanted`) las claves que no tiene localmente.
4. **`Post` (directo)**
   - Descarga únicamente las publicaciones marcadas en `wanted`.
   - Si la publicación codificada (`timestamp` 4 B + longitudes + autor + texto) supera `MAX_BODY - 1` (`95 B`), se transfiere en **fragmentos consecutivos** (`data[KEY] = 0` inicial, `1` continuación) hasta completar la longitud total indicada en el primer byte de la respuesta.

---

## 4. Temporización, presupuesto de aire y prioridad

La máquina de estados (`bbsSyncLoop` / `bbsSyncDeadline`) está diseñada para proteger la malla LoRa frente a saturación:

| Parámetro | Valor en código | Comportamiento |
|---|---|---|
| `AIRTIME_SCALE` | `1000` (**0,1 %** de aire) | Tras cada trama enviada, bloquea el siguiente envío de sincronización durante `airtime × 1000` (`radio_due`). |
| `mc.bbs.sync.interval` | `180 min` (15 a 1440) | Espera entre rondas de un mismo enlace, contada desde el final de la anterior, tanto tras éxito como tras error o aplazamiento. Varía al azar un ±10 % (`windowMs()`: de 2 h 42 min a 3 h 18 min), como los anuncios del repetidor, para que dos nodos que no se oyen no coincidan ronda tras ronda. |
| `START_MS` + `START_SPREAD_MS` | de 1 a 5 min | Espera de la primera ronda tras activar el BBS, la sincronización o cambiar un enlace. El primer minuto llena la medida del canal. |
| `BUSY_PERCENT` | `10 %` | Si el aire propio más el recibido (MeshCore y Meshtastic) del último minuto llega a este valor, la ronda no empieza y espera a su siguiente ventana. No afecta a las respuestas ni a una ronda en curso. |
| Descubrimiento | una ventana | Como mucho un `Discover` en *flood* por ventana hacia una misma identidad remota, aunque tenga varios enlaces. Los repetidores 1.19.1 (`filter`, activo por defecto) solo retransmiten uno por hora cuando 8 seguidos quedan sin respuesta durante 2 h o más: con el intervalo por defecto no llega a notarse, con uno de 15 min sí. |
| `TRANSIT_MS` | `30 s + 2 × airtime_max × 1000` | *Timeout* máximo esperando respuesta de un par. Al vencer, marca `peer timeout` y borra la ruta (`OUT_PATH_UNKNOWN`). |
| Respuestas pendientes | una por enlace (`Replies`) | Las peticiones que llegan mientras `radio_due` retiene otra respuesta esperan su turno en orden rotatorio; cuando hay un *pull* propio en curso y también una respuesta pendiente, se alterna el turno (`preferReply()`) para que un escaneo entrante de `Page` no deje sin progreso al *pull* propio. |
| Prioridad de cola | `5` (mínima) | Solo transmite cuando `_mgr->getOutboundTotal() == 0` y `!_radio->isTxActive()`. |

### Canal ocupado

La medida es `mt::ChannelUtil`, la misma que usa el NodeInfo de Meshtastic, alimentada con `getTotalAirTime() + getReceiveAirTime()`. Solo cuenta las tramas que la radio decodifica; en una compilación sin Meshtastic, el tráfico Meshtastic no se ve. En un canal siempre ocupado los tablones **no se sincronizan** y no se fuerza el envío: `mc.bbs.sync.status` muestra `error=channel busy` y `deferred` crece. La elección del umbral está en la [ztc ADR 0047](../adr/ztc/0047-bbs-sync-low-priority.md).

### Cuánto tarda una publicación

Valores calculados con el intervalo por defecto, un salto entre BBS, ruta ya conocida, una publicación y el resto del presupuesto libre:

| | SF7/62.5 CR 4/6 | SF8/62.5 CR 4/8 |
|---|---:|---:|
| Desde que empieza la ronda del par que la recibe | ~15 min | ~34 min |
| Normal (media) | ~1 h 45 min | ~2 h 5 min |
| Peor caso sin fallos | ~3 h 33 min | ~3 h 52 min |
| Cada ronda aplazada por canal | + 2 h 42 min a 3 h 18 min | igual |
| Cada ronda con una trama perdida (incluye el *timeout*) | + 3 h 16 min a 3 h 52 min | + 4 h a 4 h 36 min |

En una cadena A–B–C los tiempos se suman por salto. Con el canal siempre ocupado no hay peor caso: no llega. Antes, con rondas cada 5 min, el salto normal era de unos 15–20 min en SF7. Una ventana completa de 32 publicaciones necesita unas 8 h en SF7 por el presupuesto del 0,1 %, igual que antes.

### Aire en reposo

Por nodo y día, con un par y nada que transferir (cada nodo envía un `Summary` y responde al del otro):

| | Antes | Ahora |
|---|---:|---:|
| SF7/62.5 CR 4/6 | 86,4 s (0,1 %, el presupuesto entero) | 5,1 s (0,006 %) |
| SF8/62.5 CR 4/8 | 86,4 s (0,1 %, el presupuesto entero) | 11,3 s (0,013 %) |
| *Floods* hacia un par ausente | 96 | 8 |

Cada *flood* lo repite además toda la malla.

### Impacto real del preset de radio

Debido al presupuesto del 0,1 % (`AIRTIME_SCALE = 1000`), el tiempo entre tramas depende directamente del ancho de banda y SF configurados:

- **`869.618,62.5,7,6`:** una trama ocupa ~`287 ms` de aire → espera entre tramas de **~4 min 47 s** (una convergencia completa multi-trama puede requerir ~25–35 min).
- **`869.618,500,7,5`:** una trama ocupa ~`31–49 ms` de aire → espera entre tramas de **~31–49 s** (validado en laboratorio: `82 s` para recibir 1 publicación y `262 s` para la convergencia bidireccional completa).

---

## 5. Comandos administrativos (`mc.bbs.sync.*`)

Referencia completa en [CLI_commands.md](../CLI_commands.md):

- `mc.bbs.sync.key`: muestra la clave pública BBS del nodo (64 hex).
- `mc.bbs.sync.board.add <nombre>`: crea un nuevo tablón compartido (`#128+`) y devuelve su ID de 128 bits (32 hex).
- `mc.bbs.sync.board.join <id-32-hex> <nombre>`: une el nodo a un tablón compartido existente.
- `mc.bbs.sync.board <num>`: consulta el ID compartido de un tablón local.
- `mc.bbs.sync.peer.add <num-tablón> <clave-64-hex>`: autoriza a un par remoto en ese tablón (hasta 4 ranuras).
- `mc.bbs.sync.peer.remove <num-tablón> <clave-64-hex>`: revoca el enlace con ese par.
- `mc.bbs.sync.peer <slot>`: muestra el enlace configurado en una ranura (`1..4`).
- `mc.bbs.sync.enable [on|off]`: activa o pausa la sincronización.
- `mc.bbs.sync.interval [15-1440]`: minutos entre rondas de un enlace (por defecto `180`). Cambiarlo reinicia las rondas.
- `mc.bbs.sync.status`: muestra estado (`sync=on|off`, `peers`, último `ok`, último `error`, tramas `tx`, `air` acumulado, tablones ilegibles `disk` y rondas aplazadas por canal ocupado `deferred`). `error=channel busy` indica que la última ronda se aplazó.

---

## 6. Notas operativas y hallazgos de laboratorio

- **Reinicio de estado en `bbsSyncReset()`:** tras `mc.bbs.reset confirm`, `mc.bbs.sync.enable on` o un cambio de enlaces o de intervalo se olvidan las rutas y las esperas de la sesión anterior, y la primera ronda empieza entre 1 y 5 min después.
- **Promoción de `Discover` al recibir `Discover` del par:** si un nodo tiene un *pull* activo en `op == Discover` hacia una identidad y recibe entretanto un `Discover` desde esa misma identidad, aprende la ruta inversa y promueve su *pull* pendiente directamente a `Summary` (`RepeaterBbsSync.cpp:370-377`), evitando esperar `peer timeout` cuando el `Discover` inicial se perdió (por ejemplo al arrancar un par después que el otro).
- **Choque en el descubrimiento:** los vecinos del que pregunta reenvían su *flood* mientras el par prepara `Route`. Si esos vecinos no oyen al par, ambas tramas pueden chocar en el nodo que pregunta (visto en MeshBench, `bbs_sync_peer_revoke`, 2026-12-19, cuando `Route` salía sin retardo). `Route` espera a que termine cualquiera de esos reenvíos: la ventana LBT de los repetidores (16 ranuras, más con mucha contención) más el tiempo de aire del *flood* con un salto más (`routeDelayMs()`), unos 490 ms en SF7/62.5 CR 4/6 y unos 990 ms en SF8 CR 4/8. El mínimo son los 300 ms de las respuestas de servidor de MeshCore (`SERVER_RESPONSE_DELAY`, `examples/simple_repeater/MyMesh.cpp`, repeater-v1.19.0), que por sí solos no bastan: el reenvío más temprano termina a los 312 ms en SF7 y a los 693 ms en SF8. No cubre un reenvío que espera a su vez a otra trama. Si aun así chocan, la ronda se pierde y se reintenta en la siguiente ventana. Mientras ese nodo no aprende la ruta tampoco responde al `Summary` del par.
- **Estado `error=send` transitorio:** cuando una respuesta `reply` intenta enviarse antes de disponer de una ruta directa válida (o si la cola/datagrama falla en ese tick), `mc.bbs.sync.status` puede mostrar `error=send` hasta el siguiente ciclo completado con éxito.
