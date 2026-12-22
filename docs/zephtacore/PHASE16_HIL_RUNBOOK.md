# Fase 16 — Runbook de banco físico (3 placas)

> **Estado:** Pendiente de hardware físico (no bloquea el desarrollo diario ni la CI).
> **Base del plan:** `dev` tras PRs `#81`, `#79`, `#82` y `#83`.
> Guía base de cableado seguro y variables: [HIL_BENCH.md](HIL_BENCH.md).

Este documento agrupa **todas las pruebas y decisiones que requieren placas físicas reales** para poder ejecutarlas en una sesión dedicada sin frenar el resto del desarrollo.

---

## 1. Preparación del banco

- **3 placas:**
  - **Placa A:** companion ZephtaCore candidato (USB conectado al PC).
  - **Placa B:** companion oficial MeshCore `1.19.0` (o segundo nodo Meshtastic / BBS según la prueba).
  - **Placa C:** repeater ZephtaCore candidato (y un segundo repeater si se prueba topología diamante `#73`/`#80`).
- **Atenuación RF:** atenuadores SMA en línea **≥ 30 dB** por puerto (o cajas apantalladas). Nunca encender TX sin carga de 50 Ω.
- **Radio prioritaria (Portugal SF7 / BW 62.5 / CR 4/6):**
  ```bash
  export ZTC_HIL_TEMPRADIO=869.618,62.5,7,6,10
  ```
- **Datos a guardar por cada prueba:** revisión de placa, SHA-256 del UF2/ZIP flasheado, fecha, logs en bruto y veredicto (`PASS` / `FAIL` / `NA`).

---

## 2. Checklist de ejecución

| # | Prueba | Cómo ejecutarla | Criterio de cierre | Estado |
|---|---|---|---|---|
| 1 | Humo CLI y RF (`test_hil.py`) | `ZTC_HIL_PORT_A=... ZTC_HIL_PORT_B=... python3 -m pytest -v tests/meshbench/test_hil.py` | `ver`, `stats-core` y advert bidireccional con `flood_rx` incrementando | Pendiente |
| 2 | Latencia ACK companion oficial `1.19.0` | Placa A (ZephtaCore) ↔ Placa B (MeshCore `1.19.0`), directo y a través de Placa C. 10 DMs por sentido (al menos 3 tras 25 s en silencio). | Medir latencia real. Si responde `< 1 s`, el fallo de `interop`/`relayed_interop` en Renode es artefacto del simulador. Si supera `2 s`, abrir issue upstream con captura real | Pendiente |
| 3 | Canal Meshtastic por defecto AES-128 (`AQ==`) | Emparejar nodo Meshtastic oficial en LongFast/Portugal (`AQ==`) con ZephtaCore repeater/companion (`meshbench#831` bloquea CC310 en Renode). | Texto bidireccional, NodeInfo y traceroute OK | Pendiente |
| 4 | `#73` NADD en aire real | Topología diamante (`A → R1/R2 → B`), 20+ adverts comparando `dev` vs `#73` en Portugal SF7/BW62.5. | Medir colisiones y delta de slot. **Decidir merge de `#73` y revisitar `discover` al arrancar solo tras estos datos** | Pendiente |
| 5 | `#80` HPD en aire real | Igual que #4 aislando R1 y R2 entre sí (repetidores ocultos) y con R1/R2 oyendo al destino. | Validar si HPD mejora o penaliza la cadena normal antes de reabrir `#80` | Pendiente |
| 6 | BBS persistencia y corte de energía (QSPI NOR) | En placa BBS objetivo (p. ej. Heltec V4.3): `mc.bbs.enable on`, sync con `#79`, `mc.bbs.reset confirm` + rejoin (`R06`), y corte brusco de alimentación en escritura seguido de `mc.bbs.repair`. | Sin pérdida de `prefs.json`/`LittleFS`; `mc.bbs.repair` recupera índices | Pendiente |
| 7 | OTA y bootloaders reales | Probar USB/UF2, BLE DFU y WiFi HTTP OTA (`wifi_ota.c`). | `NVS`, `LittleFS` y `bbs_data` intactos tras actualizar | Pendiente |
| 8 | Consola web DTR + AES-256 en Wio Tracker L1 | Abrir `flasher.html`, probar silencio tras sesión binaria (debe mostrar el aviso nuevo de PR `#83`), reconectar tras reinicio y lanzar `mt.channel.add Naiokos <clave 32 B base64>`. | Aviso claro en sesión binaria; canal `Naiokos` visible como `#mt-naiokos` y persistente tras reinicio | Pendiente |
| 9 | Soak continuo 8 / 24 / 72 h | Dejar la red de 3 placas enviando tráfico periódico con captura serie y `zc.info` / `zc.stats`. | Sin reinicios inesperados, sin fuga de heap (`heap` estable) ni `tx.stalls` crecientes | Pendiente |
| 10 | Consumo en sleep y PA/FEM | Medir corriente en deep-sleep, wake por botón/RTC/LoRa y comportamiento de `KCT8103L` donde aplique. | Dentro de línea base estable | Pendiente |

---

## 3. Recordatorios para las release notes

- Los repeaters ya instalados **conservan** sus intervalos de advert guardados (direct 3 h / flood 24 h solo aplica a valores por defecto en nodos nuevos o reseteados).
- En la consola USB del companion, si una app binaria dejó una sesión abierta sin caída de DTR, es necesario desenchufar/reiniciar para volver al modo CLI de texto.

---

## 4. Plantilla de resultados

```markdown
### Sesión HIL — YYYY-MM-DD
- **Placas / revisiones:** A=..., B=..., C=...
- **Firmware SHA-256:** companion=..., repeater=..., official=1.19.0
- **Preset:** `869.618,62.5,7,6,10` (>= 30 dB atenuación)
- **Resultados:**
  1. `test_hil.py`: PASS/FAIL — notas
  2. ACK 1.19.0 (directo / relayed): median=__ ms, max=__ ms — ¿abrir issue upstream? S/N
  3. AES-128 `AQ==`: PASS/FAIL — notas
  4. `#73` NADD: dev colisiones=__/20, #73 colisiones=__/20 — decisión: ...
  5. `#80` HPD: ...
  6. QSPI NOR corte + `mc.bbs.repair`: PASS/FAIL
  7. OTA (UF2 / BLE / WiFi): PASS/FAIL
  8. Wio L1 consola web DTR + AES-256: PASS/FAIL
  9. Soak (8/24/72 h): heap min/max=__, stalls=__
  10. Sleep/PA: __ µA / notas
```
