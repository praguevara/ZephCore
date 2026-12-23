(() => {
  'use strict';

  // UUIDs matching ZephyrBLE.cpp (Secondary BBS Modem + fallback NUS)
  const BBS_SVC_UUID = '7a657068-6262-5300-8000-00805f9b34fb';
  const BBS_RX_UUID  = '7a657068-6262-5301-8000-00805f9b34fb';
  const BBS_TX_UUID  = '7a657068-6262-5302-8000-00805f9b34fb';
  const NUS_SVC_UUID = '6e400001-b5a3-f393-e0a9-e50e24dcca9e';
  const NUS_RX_UUID  = '6e400002-b5a3-f393-e0a9-e50e24dcca9e';
  const NUS_TX_UUID  = '6e400003-b5a3-f393-e0a9-e50e24dcca9e';

  // BbsModemFraming.h binary opcodes
  const MODEM_CMD_LIST_CONTACTS = 0x01;
  const MODEM_CONTACTS_FULL     = 0x01;
  const MODEM_CMD_SEND_DM       = 0x02;
  const MODEM_CMD_SELF_INFO     = 0x03;
  const MODEM_CMD_COMPANION     = 0x04;
  const MODEM_EVT_CONTACTS      = 0x81;
  const MODEM_EVT_SEND_ACK      = 0x82;
  const MODEM_EVT_RX_DM         = 0x83;
  const MODEM_EVT_SELF_INFO     = 0x84;
  const MODEM_EVT_COMPANION     = 0x85;
  const MODEM_CAP_ROOM          = 0x02;

  // MeshCore Companion protocol opcodes (NUS / USB Serial fallback)
  const CMD_APP_START     = 0x01;
  const CMD_SEND_TXT_MSG  = 0x02;
  const CMD_GET_CONTACTS  = 0x04;
  const CMD_SEND_LOGIN    = 0x1A;
  const PACKET_CONTACT    = 0x03;
  const PACKET_CONTACT_END = 0x04;
  const PACKET_SELF_INFO  = 0x05;
  const PACKET_SENT       = 0x06;
  const PACKET_CONTACT_MSG_RECV = 0x07;
  const PACKET_CONTACT_MSG_V3 = 0x10;
  const PUSH_MSG_WAITING  = 0x83;
  const CMD_SYNC_NEXT_MSG = 0x0A;
  const ADV_TYPE_ROOM     = 3;
  const TXT_TYPE_SIGNED_PLAIN = 2;

  const CHESS_GLYPHS = {
    K: '♔', Q: '♕', R: '♖', B: '♗', N: '♘', P: '♙',
    k: '♚', q: '♛', r: '♜', b: '♝', n: '♞', p: '♟',
  };

  const state = {
    transportMode: 'none', // 'ble-modem' | 'ble-nus' | 'serial' | 'demo'
    lang: 'en',
    soundOn: true,
    scanlines: true,
    seq: 1,
    contacts: [],
    selectedPkHex: '',
    modemCaps: 0,
    roomLastTs: 0,
    bbsKnownRooms: [],
    activeBoardId: 1,
    activeBoardPage: 1,
    mailPage: 1,
    activeGame: null, // { kind: 'c'|'k', id: num, status: num, turn: 'w'|'b', mySide: 'w'|'b', fenOrBoard: str, lastMove: str }
    clickSquares: [],
    bleDevice: null,
    bleRxChar: null,
    serialPort: null,
    serialReader: null,
    serialWriter: null,
    serialRxBuf: new Uint8Array(0),
    pendingWaiters: new Map(),
  };

  const el = (id) => document.getElementById(id);

  // ── WebAudio Retro Modem SFX ───────────────────────────────────────────
  let audioCtx = null;
  function tone(freq, ms, type = 'square', vol = 0.04) {
    if (!state.soundOn) return;
    try {
      if (!audioCtx) audioCtx = new (window.AudioContext || window.webkitAudioContext)();
      const osc = audioCtx.createOscillator();
      const gain = audioCtx.createGain();
      osc.type = type;
      osc.frequency.value = freq;
      gain.gain.value = vol;
      osc.connect(gain);
      gain.connect(audioCtx.destination);
      osc.start();
      osc.stop(audioCtx.currentTime + ms / 1000);
    } catch (_) {}
  }

  function playHandshakeSfx() {
    if (!state.soundOn) return;
    [980, 1180, 1650, 1850, 2100].forEach((f, i) => {
      setTimeout(() => tone(f, 55, 'sawtooth', 0.03), i * 60);
    });
  }

  // ── Terminal Log & Helpers ─────────────────────────────────────────────
  function bytesToB64(u8) {
    let bin = '';
    for (let i = 0; i < u8.length; i++) bin += String.fromCharCode(u8[i]);
    return btoa(bin);
  }

  function b64ToBytes(b64) {
    const bin = atob(b64);
    const out = new Uint8Array(bin.length);
    for (let i = 0; i < bin.length; i++) out[i] = bin.charCodeAt(i);
    return out;
  }

  function crc16Ccitt(u8) {
    let crc = 0xffff;
    for (let i = 0; i < u8.length; i++) {
      crc ^= (u8[i] << 8);
      for (let b = 0; b < 8; b++) {
        crc = (crc & 0x8000) ? (((crc << 1) ^ 0x1021) & 0xffff) : ((crc << 1) & 0xffff);
      }
    }
    return crc;
  }

  function appendLog(cls, text) {
    const log = el('terminal-log');
    const div = document.createElement('div');
    div.className = cls;
    const ts = new Date().toTimeString().slice(0, 8);
    div.textContent = `[${ts}] ${text}`;
    log.appendChild(div);
    log.scrollTop = log.scrollHeight;
  }

  function hexFromBytes(u8) {
    return Array.from(u8).map((b) => b.toString(16).padStart(2, '0')).join('');
  }

  function bytesFromHex(hex) {
    const clean = hex.replace(/[^0-9a-fA-F]/g, '');
    const out = new Uint8Array(clean.length / 2);
    for (let i = 0; i < out.length; i++) {
      out[i] = parseInt(clean.slice(i * 2, i * 2 + 2), 16);
    }
    return out;
  }

  function readCString(u8, start, maxLen) {
    let end = start;
    const lim = Math.min(u8.length, start + maxLen);
    while (end < lim && u8[end] !== 0) end++;
    return new TextDecoder().decode(u8.slice(start, end));
  }

  function refreshContactSelect() {
    const sel = el('sel-target');
    sel.innerHTML = '';
    for (const c of state.contacts) {
      const opt = document.createElement('option');
      opt.value = c.pkHex;
      opt.textContent = `${c.name} (${c.pkHex.slice(0, 8)})`;
      sel.appendChild(opt);
    }
    if (state.contacts.length > 0 && !state.selectedPkHex) {
      state.selectedPkHex = state.contacts[0].pkHex;
    }
    if (state.selectedPkHex) sel.value = state.selectedPkHex;
    el('btn-hello').disabled = state.transportMode === 'none' || !state.selectedPkHex;
  }

  function updateStatusBar(kv) {
    if (kv.n) el('st-bbs').textContent = `BBS: ${kv.n} (${kv.lang || '?'})`;
    if (kv.mail !== undefined) el('st-mail').textContent = `MAIL: ${kv.mail}`;
    if (kv.turn !== undefined) el('st-turns').textContent = `TURNS: ${kv.turn}`;
    if (kv.m !== undefined) el('st-motd').textContent = `MOTD: ${kv.m || '-'}`;
    if (kv.rm !== undefined) {
      el('lbl-room-status').textContent = kv.rm === '0'
        ? 'Local BBS Room: off'
        : `Local BBS Room: ${kv.rm} (${kv.rmpk || '-'})`;
      refreshRoomSelect();
    }
  }

  function parseKvPayload(payload) {
    const out = {};
    for (const part of payload.split(';')) {
      const eq = part.indexOf('=');
      if (eq > 0) out[part.slice(0, eq)] = part.slice(eq + 1);
    }
    return out;
  }

  // ── Inbound DM Dispatcher ──────────────────────────────────────────────
  function handleIncomingBbsText(fromHex, text, snrText = '') {
    appendLog('line-rx', `<< [${fromHex.slice(0, 8)}${snrText}] ${text}`);
    tone(1320, 40, 'sine', 0.025);

    if (!text.startsWith('@B1:')) {
      return;
    }
    const parts = text.split(':');
    // @B1:<OK|ERR>:<seq>:<pg>/<tot>:<payload...>
    const status = parts[1] || '';
    const seqStr = parts[2] || '';
    const pageStr = parts[3] || '1/1';
    const payload = parts.slice(4).join(':');

    // Auto-detect game state updates (including async bot move replies)
    if (status === 'OK' && (payload.startsWith('c;') || payload.startsWith('k;'))) {
      applyGamePayload(payload);
    }

    const waiter = state.pendingWaiters.get(seqStr);
    if (waiter) {
      state.pendingWaiters.delete(seqStr);
      waiter({ ok: status === 'OK', status, seq: seqStr, pageStr, payload });
    }
  }

  function sendBbsRaw(text) {
    if (!state.selectedPkHex && state.transportMode !== 'demo') {
      appendLog('line-err', 'No target BBS contact selected.');
      return Promise.resolve();
    }
    appendLog('line-tx', `>> ${text}`);
    tone(880, 25, 'square', 0.02);

    if (state.transportMode === 'demo') {
      return demoHandleSend(text);
    }
    if (state.transportMode === 'ble-modem') {
      const pk = bytesFromHex(state.selectedPkHex);
      const txtBytes = new TextEncoder().encode(text);
      const frame = new Uint8Array(8 + txtBytes.length);
      frame[0] = MODEM_CMD_SEND_DM;
      frame.set(pk.slice(0, 6), 1);
      frame[7] = Math.min(255, txtBytes.length);
      frame.set(txtBytes.slice(0, frame[7]), 8);
      return state.bleRxChar.writeValue(frame);
    }
    // Companion protocol (BLE NUS or USB Serial): CMD_SEND_TXT_MSG
    const pk = bytesFromHex(state.selectedPkHex);
    const txtBytes = new TextEncoder().encode(text);
    const frame = new Uint8Array(13 + txtBytes.length);
    const ts = Math.floor(Date.now() / 1000);
    frame[0] = CMD_SEND_TXT_MSG;
    frame[1] = 0x00; // TXT_TYPE_PLAIN
    frame[2] = 0x00; // attempt
    frame[3] = ts & 0xff;
    frame[4] = (ts >> 8) & 0xff;
    frame[5] = (ts >> 16) & 0xff;
    frame[6] = (ts >> 24) & 0xff;
    frame.set(pk.slice(0, 6), 7);
    frame.set(txtBytes, 13);
    return sendCompanionFrame(frame);
  }

  function sendB1(cmdAndArgs) {
    const s = String(state.seq++);
    const colon = cmdAndArgs.indexOf(':');
    const full = colon >= 0
      ? `@B1:${cmdAndArgs.slice(0, colon)}:${s}:${cmdAndArgs.slice(colon + 1)}`
      : `@B1:${cmdAndArgs}:${s}`;

    return new Promise((resolve, reject) => {
      const timer = setTimeout(() => {
        state.pendingWaiters.delete(s);
        reject(new Error(`Timeout waiting reply seq=${s}`));
      }, 12000);
      state.pendingWaiters.set(s, (res) => {
        clearTimeout(timer);
        resolve(res);
      });
      sendBbsRaw(full).catch((err) => {
        clearTimeout(timer);
        state.pendingWaiters.delete(s);
        reject(err);
      });
    });
  }

  // ── BLE Modem + NUS Fallback Transport ─────────────────────────────────
  function handleModemEvent(u8) {
    if (!u8 || u8.length === 0) return;
    const op = u8[0];
    if (op === MODEM_EVT_SELF_INFO && u8.length >= 8) {
      const nameLen = u8[7];
      const name = new TextDecoder().decode(u8.slice(8, 8 + nameLen));
      state.modemCaps = u8.length > 8 + nameLen ? u8[8 + nameLen] : 0;
      appendLog('line-sys', `Modem Self: ${name} (${hexFromBytes(u8.slice(1, 7))}) caps=0x${state.modemCaps.toString(16)}`);
    } else if (op === MODEM_EVT_CONTACTS && u8.length >= 3) {
      const done = u8[1] !== 0;
      const cnt = u8[2];
      let off = 3;
      for (let i = 0; i < cnt && off + 8 <= u8.length; i++) {
        const pkHex = hexFromBytes(u8.slice(off, off + 6));
        const type = u8[off + 6];
        const nlen = u8[off + 7];
        const name = new TextDecoder().decode(u8.slice(off + 8, off + 8 + nlen));
        off += 8 + nlen;
        if (!state.contacts.some((c) => c.pkHex === pkHex)) {
          state.contacts.push({ pkHex, type, name: name || pkHex });
        }
      }
      refreshContactSelect();
      refreshRoomSelect();
      if (done) appendLog('line-sys', `Contacts synced: ${state.contacts.length}`);
    } else if (op === MODEM_EVT_SEND_ACK && u8.length >= 10) {
      const st = u8[1];
      if (st !== 0) appendLog('line-err', `Modem TX failed status=${st}`);
    } else if (op === MODEM_EVT_RX_DM && u8.length >= 13) {
      const pkHex = hexFromBytes(u8.slice(1, 7));
      const snrRaw = (u8[11] << 24) >> 24;
      const tlen = u8[12];
      const txt = new TextDecoder().decode(u8.slice(13, 13 + tlen));
      handleIncomingBbsText(pkHex, txt, ` ${(snrRaw / 4).toFixed(1)}dB`);
    } else if (op === MODEM_EVT_COMPANION && u8.length >= 2) {
      handleCompanionFrame(u8.slice(1));
    }
  }

  function handleCompanionFrame(u8) {
    if (!u8 || u8.length === 0) return;
    const code = u8[0];
    if (code === PACKET_SELF_INFO) {
      sendCompanionFrame(new Uint8Array([CMD_GET_CONTACTS]));
    } else if (code === PACKET_CONTACT && u8.length >= 132) {
      const pkHex = hexFromBytes(u8.slice(1, 7));
      const pkFullHex = hexFromBytes(u8.slice(1, 33));
      const type = u8[33];
      const name = readCString(u8, 100, 32);
      const existing = state.contacts.find((c) => c.pkHex === pkHex);
      if (existing) {
        existing.pkFullHex = pkFullHex;
      } else {
        state.contacts.push({ pkHex, pkFullHex, type, name: name || pkHex });
      }
      refreshContactSelect();
      refreshRoomSelect();
    } else if (code === PACKET_CONTACT_END) {
      appendLog('line-sys', `Contacts synced: ${state.contacts.length}`);
    } else if (code === PUSH_MSG_WAITING) {
      sendCompanionFrame(new Uint8Array([CMD_SYNC_NEXT_MSG]));
    } else if (code === PACKET_CONTACT_MSG_RECV && u8.length >= 13) {
      const pkHex = hexFromBytes(u8.slice(1, 7));
      const txtType = u8[8];
      const ts = u8[9] | (u8[10] << 8) | (u8[11] << 16) | (u8[12] << 24);
      if (txtType === TXT_TYPE_SIGNED_PLAIN && u8.length >= 17) {
        const senderPrefix = hexFromBytes(u8.slice(13, 17));
        const txt = new TextDecoder().decode(u8.slice(17));
        appendRoomLog('line-rx', pkHex, senderPrefix, ts, txt);
      } else {
        const txt = new TextDecoder().decode(u8.slice(13));
        handleIncomingBbsText(pkHex, txt);
      }
      if (state.transportMode !== 'ble-modem') {
        sendCompanionFrame(new Uint8Array([CMD_SYNC_NEXT_MSG]));
      }
    } else if (code === PACKET_CONTACT_MSG_V3 && u8.length >= 16) {
      const snrRaw = (u8[1] << 24) >> 24;
      const pkHex = hexFromBytes(u8.slice(4, 10));
      const txtType = u8[11];
      if (txtType === TXT_TYPE_SIGNED_PLAIN && u8.length >= 20) {
        const ts = u8[12] | (u8[13] << 8) | (u8[14] << 16) | (u8[15] << 24);
        const senderPrefix = hexFromBytes(u8.slice(16, 20));
        const txt = new TextDecoder().decode(u8.slice(20));
        appendRoomLog('line-rx', pkHex, senderPrefix, ts, txt);
      } else {
        const txt = new TextDecoder().decode(u8.slice(15));
        handleIncomingBbsText(pkHex, txt, ` ${(snrRaw / 4).toFixed(1)}dB`);
      }
      sendCompanionFrame(new Uint8Array([CMD_SYNC_NEXT_MSG]));
    } else if (code === PACKET_SENT) {
      // TX accepted by radio
    }
  }

  async function sendCompanionFrame(frame) {
    if (state.transportMode === 'ble-modem') {
      const wrapped = new Uint8Array(1 + frame.length);
      wrapped[0] = MODEM_CMD_COMPANION;
      wrapped.set(frame, 1);
      await state.bleRxChar.writeValue(wrapped);
    } else if (state.transportMode === 'ble-nus') {
      await state.bleRxChar.writeValue(frame);
    } else if (state.transportMode === 'serial') {
      const pkt = new Uint8Array(3 + frame.length);
      pkt[0] = 0x3c; // '<'
      pkt[1] = frame.length & 0xff;
      pkt[2] = (frame.length >> 8) & 0xff;
      pkt.set(frame, 3);
      await state.serialWriter.write(pkt);
    }
  }

  async function connectBle() {
    if (!navigator.bluetooth) {
      appendLog('line-err', 'Web Bluetooth not supported in this browser.');
      return;
    }
    const dev = await navigator.bluetooth.requestDevice({
      acceptAllDevices: true,
      optionalServices: [BBS_SVC_UUID, NUS_SVC_UUID],
    });
    const server = await dev.gatt.connect();
    state.bleDevice = dev;
    state.contacts = [];
    forgetRoom();
    state.selectedPkHex = '';

    try {
      const svc = await server.getPrimaryService(BBS_SVC_UUID);
      const rx = await svc.getCharacteristic(BBS_RX_UUID);
      const tx = await svc.getCharacteristic(BBS_TX_UUID);
      await tx.startNotifications();
      tx.addEventListener('characteristicvaluechanged', (ev) => {
        handleModemEvent(new Uint8Array(ev.target.value.buffer));
      });
      state.bleRxChar = rx;
      state.transportMode = 'ble-modem';
      el('st-transport').textContent = `LINK: BLE MODEM (${dev.name || 'Node'})`;
      playHandshakeSfx();
      await rx.writeValue(new Uint8Array([MODEM_CMD_SELF_INFO]));
      await rx.writeValue(new Uint8Array([MODEM_CMD_LIST_CONTACTS, MODEM_CONTACTS_FULL]));
    } catch (_) {
      const svc = await server.getPrimaryService(NUS_SVC_UUID);
      const rx = await svc.getCharacteristic(NUS_RX_UUID);
      const tx = await svc.getCharacteristic(NUS_TX_UUID);
      await tx.startNotifications();
      tx.addEventListener('characteristicvaluechanged', (ev) => {
        handleCompanionFrame(new Uint8Array(ev.target.value.buffer));
      });
      state.bleRxChar = rx;
      state.transportMode = 'ble-nus';
      el('st-transport').textContent = `LINK: BLE NUS (${dev.name || 'Node'})`;
      playHandshakeSfx();
      await sendCompanionFrame(new Uint8Array([CMD_APP_START, 3, 0, 0, 0, 0, 0, 0x5a]));
    }
    refreshContactSelect();
  }

  async function connectSerial() {
    if (!navigator.serial) {
      appendLog('line-err', 'Web Serial not supported in this browser.');
      return;
    }
    const port = await navigator.serial.requestPort();
    await port.open({ baudRate: 115200 });
    state.serialPort = port;
    state.serialWriter = port.writable.getWriter();
    state.serialReader = port.readable.getReader();
    state.transportMode = 'serial';
    state.contacts = [];
    forgetRoom();
    state.selectedPkHex = '';
    el('st-transport').textContent = 'LINK: USB SERIAL';
    playHandshakeSfx();

    (async () => {
      while (true) {
        const { value, done } = await state.serialReader.read();
        if (done) break;
        if (!value) continue;
        const merged = new Uint8Array(state.serialRxBuf.length + value.length);
        merged.set(state.serialRxBuf, 0);
        merged.set(value, state.serialRxBuf.length);
        state.serialRxBuf = merged;

        while (state.serialRxBuf.length >= 3) {
          if (state.serialRxBuf[0] !== 0x3e) { // '>'
            state.serialRxBuf = state.serialRxBuf.slice(1);
            continue;
          }
          const len = state.serialRxBuf[1] | (state.serialRxBuf[2] << 8);
          if (state.serialRxBuf.length < 3 + len) break;
          const payload = state.serialRxBuf.slice(3, 3 + len);
          state.serialRxBuf = state.serialRxBuf.slice(3 + len);
          handleCompanionFrame(payload);
        }
      }
    })().catch((e) => appendLog('line-err', `Serial stopped: ${e.message}`));

    await sendCompanionFrame(new Uint8Array([CMD_APP_START, 3, 0, 0, 0, 0, 0, 0x5a]));
  }

  // ── Offline @B1: Simulator (for instant UI evaluation) ─────────────────
  const demoDb = {
    lang: 'en',
    motd: 'Bienvenidos a ZephCore BBS!',
    boards: [
      { id: 1, name: 'general', posts: [{ seq: 1, pinned: true, author: 'SysOp', text: 'Welcome to LoRa BBS!' }] },
      { id: 2, name: 'radio', posts: [{ seq: 1, pinned: false, author: 'EA3ZEP', text: '868 MHz test SNR +8.5 dB' }] },
    ],
    mail: [{ id: 1, unread: true, from: 'SysOp', text: '73! Try graphical Chess or Checkers in tab 4.' }],
    wall: [{ id: 1, author: 'SysOp', text: 'Mesh node online!' }],
    polls: [{ id: 1, q: 'Best band?', opts: [{ l: '868MHz', v: 4 }, { l: '433MHz', v: 1 }] }],
    bulletins: [{ id: 1, key: 'rules', title: 'BBS Rules', body: 'Keep messages short, zero spam on LoRa.' }],
    chess: new Map(),
    checkers: new Map(),
    nextGameId: 1,
    nextSeq: 2,
    doorsScore: 30,
    roomPosts: [
      { ts: 1796255900, author: 'SysOp', text: 'Welcome to the local Virtual Room!' },
      { ts: 1796255960, author: 'Ana', text: 'Signal from ridge +6dB' },
    ],
    nextMediaId: 2,
    media: [{
      id: 1,
      kind: 'ansi',
      title: 'ZephBBS Banner',
      author: 'SysOp',
      bytes: new TextEncoder().encode('+------------------+\n|   ZEPHCORE BBS   |\n| LoRa  868/915MHz |\n|  73 de SysOp!    |\n+------------------+\n'),
    }],
    mediaUploads: new Map(),
  };

  // Room state belongs to one BBS.
  function forgetRoom() {
    state.roomLastTs = 0;
    state.bbsKnownRooms = [];
  }

  function startDemo() {
    state.transportMode = 'demo';
    forgetRoom();
    state.contacts = [{ pkHex: 'b0b0b0b0b001', type: 1, name: 'V43-Repeater-BBS' }];
    state.selectedPkHex = 'b0b0b0b0b001';
    el('st-transport').textContent = 'LINK: OFFLINE DEMO';
    playHandshakeSfx();
    refreshContactSelect();
    doHello();
  }

  function demoReply(seq, payload, ok = true, pg = '1/1') {
    const line = `@B1:${ok ? 'OK' : 'ERR'}:${seq}:${pg}:${payload}`;
    setTimeout(() => handleIncomingBbsText('b0b0b0b0b001', line, ' +12.0dB'), 90);
  }

  function demoHandleSend(text) {
    if (!text.startsWith('@B1:')) {
      setTimeout(() => handleIncomingBbsText('b0b0b0b0b001', `Demo TEXT reply to: ${text}`), 90);
      return Promise.resolve();
    }
    const parts = text.slice(4).split(':');
    const cmd = parts[0];
    const seq = parts[1] || '1';
    if (cmd === 'HELLO') {
      const turnCount = [...demoDb.chess.values(), ...demoDb.checkers.values()].filter((g) => g.turn === 'w').length;
      demoReply(seq, `v=1;lang=${demoDb.lang};acc=open;mail=${demoDb.mail.length};turn=${turnCount};b=${demoDb.boards.length};rm=open;rmpk=aabbccddeeff;n=DemoUser;m=${demoDb.motd}`);
    } else if (cmd === 'NODE') {
      demoReply(seq, 'n=V43-Repeater;mv=4120;up=1840;nb=5;snr=8.5;rssi=-79;h=0');
    } else if (cmd === 'LIST') {
      const what = parts[2];
      if (what === 'rooms') demoReply(seq, 'L:aabbccddeeff:DemoNode Room:0:0|R:112233445566:Hilltop Room:45:1');
      else if (what === 'boards') demoReply(seq, demoDb.boards.map((b) => `${b.id}:${b.name}:${b.posts.length}`).join('|'));
      else if (what === 'mail') demoReply(seq, demoDb.mail.map((m) => `${m.id}${m.unread ? '*' : '_'}${m.from}:${m.text}`).join('|'));
      else if (what === 'wall') demoReply(seq, demoDb.wall.map((w) => `${w.id}@${w.author}:${w.text}`).join('|'));
      else if (what === 'bulletins') demoReply(seq, demoDb.bulletins.map((b) => `${b.id}:${b.key}:${b.title}`).join('|'));
      else if (what === 'polls') {
        const p = demoDb.polls[0];
        demoReply(seq, `${p.id}:${p.q}:${p.opts.map((o, i) => `${i + 1}=${o.l}(${o.v})`).join(',')}`);
      } else if (what === 'users') demoReply(seq, 'DemoUser:-|SysOp:s');
      else if (what === 'hof') demoReply(seq, `DemoUser:${demoDb.doorsScore}|SysOp:120`);
      else if (what === 'games') {
        const items = [];
        for (const g of demoDb.chess.values()) items.push(`c${g.id}${g.turn === 'w' ? '*' : '_'}Bot:${g.status}`);
        for (const g of demoDb.checkers.values()) items.push(`k${g.id}${g.turn === 'w' ? '*' : '_'}Bot:${g.status}`);
        demoReply(seq, items.join('|'));
      }
    } else if (cmd === 'READ') {
      const what = parts[2], id = Number(parts[3]);
      if (what === 'board') {
        const b = demoDb.boards.find((x) => x.id === id);
        if (!b) demoReply(seq, 'POST_ERR', false, '0/0');
        else demoReply(seq, b.posts.map((p) => `${p.seq}${p.pinned ? '*' : ''}@${p.author}:${p.text}`).join('|'));
      } else if (what === 'mail') {
        const m = demoDb.mail.find((x) => x.id === id);
        if (!m) demoReply(seq, 'NOT_FOUND', false, '0/0');
        else { m.unread = false; demoReply(seq, `${m.id}@${m.from}:${m.text}`); }
      } else if (what === 'bulletin') {
        const b = demoDb.bulletins.find((x) => x.id === id);
        if (!b) demoReply(seq, 'NOT_FOUND', false, '0/0');
        else demoReply(seq, `${b.title}:${b.body}`);
      }
    } else if (cmd === 'ROOM_INFO') {
      demoReply(seq, `on=1;acc=open;rd=1;wr=1;n=DemoNode Room;pk=aabbccddeeff;cnt=${demoDb.roomPosts.length};cl=2`);
    } else if (cmd === 'ROOM_AUTH') {
      demoReply(seq, 'authed=1');
    } else if (cmd === 'ROOM_READ') {
      const arg = parts[2] || '1';
      let posts = demoDb.roomPosts;
      if (arg.startsWith('s=')) {
        const s = Number(arg.slice(2)) || 0;
        posts = posts.filter((p) => p.ts > s);
      } else {
        posts = [...posts].reverse().slice(0, 2);
      }
      demoReply(seq, posts.map((p) => `${p.ts}@${p.author}:${p.text}`).join('|'));
    } else if (cmd === 'ROOM_POST') {
      const txt = parts.slice(2).join(':');
      const ts = Math.floor(Date.now() / 1000);
      demoDb.roomPosts.push({ ts, author: 'DemoUser', text: txt });
      demoReply(seq, `ts=${ts}`);
    } else if (cmd === 'POST') {
      const bid = Number(parts[2]), msg = parts.slice(3).join(':');
      const b = demoDb.boards.find((x) => x.id === bid);
      if (b && msg) { const s = demoDb.nextSeq++; b.posts.push({ seq: s, pinned: false, author: 'DemoUser', text: msg }); demoReply(seq, `seq=${s}`); }
    } else if (cmd === 'GAME_NEW') {
      const kind = parts[2];
      const id = demoDb.nextGameId++;
      if (kind === 'ck' || kind === 'checkers') {
        demoDb.checkers.set(id, { id, status: 0, turn: 'w', mySide: 'w', lastMove: '-', board: 'wwwwwwwwwwww........bbbbbbbbbbbb' });
      } else {
        demoDb.chess.set(id, { id, status: 0, turn: 'w', mySide: 'w', lastMove: '-', fen: 'rnbqkbnr/pppppppp/8/8/8/8/PPPPPPPP/RNBQKBNR w KQkq - 0 1' });
      }
      demoReply(seq, `id=${id};side=w;turn=w`);
    } else if (cmd === 'GAME_STATE') {
      const kind = parts[2], id = Number(parts[3]);
      if (kind === 'ck' || kind === 'checkers') {
        const g = demoDb.checkers.get(id);
        if (!g) demoReply(seq, 'NOT_FOUND', false, '0/0');
        else demoReply(seq, `k;${g.id};${g.status};${g.turn};${g.mySide};${g.lastMove};${g.board}`);
      } else {
        const g = demoDb.chess.get(id);
        if (!g) demoReply(seq, 'NOT_FOUND', false, '0/0');
        else demoReply(seq, `c;${g.id};${g.status};${g.mySide};${g.lastMove};${g.fen}`);
      }
    } else if (cmd === 'GAME_MOVE') {
      const kind = parts[2], id = Number(parts[3]), mv = parts[4] || '';
      if (kind === 'c' || kind === 'chess') {
        const g = demoDb.chess.get(id);
        if (!g) demoReply(seq, 'NOT_FOUND', false, '0/0');
        else {
          g.lastMove = mv;
          demoReply(seq, `c;${g.id};0;b;${mv};${g.fen}`);
        }
      } else {
        const g = demoDb.checkers.get(id);
        if (!g) demoReply(seq, 'NOT_FOUND', false, '0/0');
        else { g.lastMove = mv; demoReply(seq, `k;${g.id};0;b;${mv};${g.board}`); }
      }
    } else if (cmd === 'DOOR') {
      demoDb.doorsScore += 5;
      demoReply(seq, `Demo ${parts[2]} ok (score=${demoDb.doorsScore})`);
    } else if (cmd === 'FEEDS') {
      const what = parts[2] || 'summary';
      if (what === 'weather' || what === 'wx') {
        demoReply(seq, 'valid=1;old=0;t=214;hum=58;wind=125;wmo=1;prec=10;ts=1796256000;loc=V43-Hill');
      } else if (what === 'solar') {
        demoReply(seq, 'valid=1;old=0;sfi=168;sn=142;a=8;k=2;x=C1.4;b80=Good;b20=Fair;b15=Good;ts=1796256000');
      } else if (what === 'news') {
        demoReply(seq, 'src=LoRaMesh;old=0;1:ZephCore BBS Phase 3 WiFi Feeds live|2:868 MHz Solar Node propagation');
      } else {
        demoReply(seq, 'wx=1;wx_old=0;sol=1;sol_old=0;rss=1;rss_n=2;rss_old=0');
      }
    } else if (cmd === 'MEDIA_LIST') {
      const tot = Math.max(1, Math.ceil(demoDb.media.length / 3));
      const pg = Math.min(Math.max(Number(parts[2]) || 1, 1), tot);
      const list = demoDb.media.slice((pg - 1) * 3, pg * 3).map((m) => {
        const ch = Math.ceil(m.bytes.length / 64);
        return `${m.id}:${m.kind}:${m.bytes.length}:${ch}:${m.title}`;
      }).join('|');
      demoReply(seq, list, true, `${pg}/${tot}`);
    } else if (cmd === 'MEDIA_INFO') {
      const m = demoDb.media.find((x) => x.id === Number(parts[2]));
      if (!m) demoReply(seq, 'NOT_FOUND', false, '0/0');
      else {
        const ch = Math.ceil(m.bytes.length / 64);
        const crc = crc16Ccitt(m.bytes).toString(16).padStart(4, '0');
        demoReply(seq, `id=${m.id};k=${m.kind};sz=${m.bytes.length};ch=${ch};crc=${crc};by=${m.author};t=${m.title}`);
      }
    } else if (cmd === 'MEDIA_GET') {
      const m = demoDb.media.find((x) => x.id === Number(parts[2]));
      const ch = Number(parts[3] || 1);
      const tot = m ? Math.ceil(m.bytes.length / 64) : 0;
      if (!m || ch < 1 || ch > tot) demoReply(seq, 'NOT_FOUND', false, '0/0');
      else {
        const slice = m.bytes.slice((ch - 1) * 64, ch * 64);
        demoReply(seq, bytesToB64(slice), true, `${ch}/${tot}`);
      }
    } else if (cmd === 'MEDIA_PUT_START') {
      const kind = parts[2], sz = Number(parts[3]), crc = parseInt(parts[4], 16), title = parts.slice(5).join(':');
      const ch = Math.ceil(sz / 64);
      demoDb.mediaUploads.set(0, { kind, sz, ch, crc, title: title || 'media', chunks: new Map() });
      demoReply(seq, `slot=0;ch=${ch};csz=64`);
    } else if (cmd === 'MEDIA_PUT_CHUNK') {
      const u = demoDb.mediaUploads.get(Number(parts[2]));
      const ch = Number(parts[3]);
      if (!u) demoReply(seq, 'CHUNK_ERR', false, '0/0');
      else { u.chunks.set(ch, b64ToBytes(parts[4])); demoReply(seq, `ok=${ch}`); }
    } else if (cmd === 'MEDIA_PUT_END') {
      const u = demoDb.mediaUploads.get(Number(parts[2]));
      if (!u || u.chunks.size < u.ch) demoReply(seq, 'INCOMPLETE', false, '0/0');
      else {
        const out = new Uint8Array(u.sz);
        for (let c = 1; c <= u.ch; c++) out.set(u.chunks.get(c), (c - 1) * 64);
        if (crc16Ccitt(out) !== u.crc) demoReply(seq, 'BAD_CRC', false, '0/0');
        else {
          const id = demoDb.nextMediaId++;
          demoDb.media.unshift({ id, kind: u.kind, title: u.title, author: 'DemoUser', bytes: out });
          demoDb.mediaUploads.delete(Number(parts[2]));
          demoReply(seq, `id=${id}`);
        }
      }
    } else if (cmd === 'MEDIA_DEL') {
      const id = Number(parts[2]);
      demoDb.media = demoDb.media.filter((x) => x.id !== id);
      demoReply(seq, 'deleted');
    } else {
      demoReply(seq, 'OK');
    }
    return Promise.resolve();
  }

  // ── Chess / Checkers Board Renderer ────────────────────────────────────
  function expandFenRows(fenBoard) {
    const rows = fenBoard.split('/');
    const out = [];
    for (let r = 0; r < 8; r++) {
      const row = [];
      for (const ch of (rows[r] || '')) {
        if (ch >= '1' && ch <= '8') {
          for (let k = 0; k < Number(ch); k++) row.push('');
        } else {
          row.push(ch);
        }
      }
      while (row.length < 8) row.push('');
      out.push(row);
    }
    return out;
  }

  function applyGamePayload(payload) {
    const p = payload.split(';');
    if (p[0] === 'c' && p.length >= 6) {
      const id = Number(p[1]);
      const status = Number(p[2]);
      const fourth = p[3];
      const fen = p.slice(5).join(';');
      const fenParts = fen.split(' ');
      const curTurn = fenParts[1] || fourth;
      const mySide = (state.activeGame && state.activeGame.id === id && state.activeGame.kind === 'c')
        ? state.activeGame.mySide : fourth;
      state.activeGame = { kind: 'c', id, status, turn: curTurn, mySide, lastMove: p[4], fenOrBoard: fen };
    } else if (p[0] === 'k') {
      const id = Number(p[1]);
      const status = Number(p[2]);
      const turn = p[3];
      // GAME_STATE has 7 fields (k;id;st;turn;side;last;board), GAME_MOVE has 6 fields (k;id;st;turn;mv;board)
      const isFullState = p.length >= 7;
      const mySide = isFullState ? p[4] : ((state.activeGame && state.activeGame.id === id) ? state.activeGame.mySide : 'w');
      const lastMove = isFullState ? p[5] : p[4];
      const board = isFullState ? p[6] : p[5];
      state.activeGame = { kind: 'k', id, status, turn, mySide, lastMove, fenOrBoard: board };
    }
    renderActiveBoard();
  }

  function renderActiveBoard() {
    const grid = el('board-grid');
    grid.innerHTML = '';
    const g = state.activeGame;
    if (!g) {
      el('lbl-game-title').textContent = 'No match selected';
      el('lbl-game-meta').textContent = '-';
      return;
    }
    const statusMap = ['ACTIVE', 'WHITE WON', 'BLACK WON', 'DRAW'];
    el('lbl-game-title').textContent = `${g.kind === 'c' ? 'Chess' : 'Checkers'} #${g.id}`;
    el('lbl-game-meta').textContent = `Status: ${statusMap[g.status] || g.status} | Turn: ${g.turn.toUpperCase()} | You: ${g.mySide.toUpperCase()} | Last: ${g.lastMove}`;

    let matrix = Array.from({ length: 8 }, () => Array(8).fill(''));
    if (g.kind === 'c') {
      matrix = expandFenRows(g.fenOrBoard.split(' ')[0]);
    } else {
      const b = g.fenOrBoard || '';
      for (let i = 0; i < 32 && i < b.length; i++) {
        const ch = b[i];
        const r = i >> 2; // rank 0..7 bottom-up
        const f = (i & 3) * 2 + (r & 1);
        matrix[7 - r][f] = ch === '.' ? '' : ch;
      }
    }

    for (let vr = 0; vr < 8; vr++) {
      for (let vf = 0; vf < 8; vf++) {
        const rankIdx = 7 - vr; // 7 down to 0
        const fileIdx = vf;
        const coord = `${String.fromCharCode(97 + fileIdx)}${rankIdx + 1}`;
        const cell = document.createElement('div');
        const isDark = ((rankIdx + fileIdx) & 1) === 0;
        cell.className = `sq ${isDark ? 'dark' : 'light'}`;
        if (state.clickSquares.includes(coord)) cell.classList.add('selected');

        const piece = matrix[vr][vf];
        if (piece) {
          const span = document.createElement('span');
          const isWhite = piece === piece.toUpperCase();
          span.className = isWhite ? 'piece-w' : 'piece-b';
          if (g.kind === 'c') {
            span.textContent = CHESS_GLYPHS[piece] || piece;
          } else {
            span.textContent = (piece === 'W' || piece === 'B') ? '♛' : '●';
          }
          cell.appendChild(span);
        }

        const cLbl = document.createElement('span');
        cLbl.className = 'sq-coord';
        cLbl.textContent = coord;
        cell.appendChild(cLbl);

        cell.addEventListener('click', () => onSquareClick(coord));
        grid.appendChild(cell);
      }
    }
  }

  function onSquareClick(coord) {
    if (!state.activeGame) return;
    if (state.clickSquares[state.clickSquares.length - 1] === coord) return;
    state.clickSquares.push(coord);
    el('txt-manual-move').value = state.clickSquares.join('');
    renderActiveBoard();
    // Auto-submit 2-click move for Chess (4 chars), keep chainable or manual for Checkers multi-jump
    if (state.activeGame.kind === 'c' && state.clickSquares.length >= 2) {
      const mv = state.clickSquares.slice(0, 2).join('');
      state.clickSquares = [];
      playMove(mv);
    }
  }

  async function playMove(mv) {
    if (!state.activeGame || !mv) return;
    try {
      const res = await sendB1(`GAME_MOVE:${state.activeGame.kind}:${state.activeGame.id}:${mv}`);
      if (!res.ok) appendLog('line-err', `Move rejected: ${res.payload}`);
      state.clickSquares = [];
      renderActiveBoard();
    } catch (e) {
      appendLog('line-err', e.message);
    }
  }

  // ── UI Actions ─────────────────────────────────────────────────────────
  async function doHello() {
    try {
      const res = await sendB1('HELLO');
      if (res.ok) updateStatusBar(parseKvPayload(res.payload));
    } catch (e) {
      appendLog('line-err', e.message);
    }
  }

  async function loadBoards() {
    const entries = [];
    let pages = 1;
    for (let page = 1; page <= pages; page++) {
      const res = await sendB1(`LIST:boards:${page}`);
      if (!res.ok) throw new Error(res.payload);
      pages = Number(res.pageStr.split('/')[1]) || 1;
      if (res.payload) entries.push(...res.payload.split('|'));
    }
    const box = el('boards-list');
    box.innerHTML = '';
    for (const item of entries) {
      const [id, name, cnt] = item.split(':');
      const d = document.createElement('div');
      d.className = 'card-item clickable';
      d.textContent = `#${id} ${name} (${cnt || 0} posts)`;
      d.onclick = () => {
        state.activeBoardId = Number(id);
        state.activeBoardPage = 1;
        loadBoardPosts();
      };
      box.appendChild(d);
    }
  }

  async function loadBoardPosts() {
    el('lbl-active-board').textContent = `Board #${state.activeBoardId} (p.${state.activeBoardPage})`;
    const res = await sendB1(`READ:board:${state.activeBoardId}:${state.activeBoardPage}`);
    const box = el('posts-list');
    box.innerHTML = '';
    if (!res.ok || !res.payload) return;
    for (const item of res.payload.split('|')) {
      const d = document.createElement('div');
      d.className = 'card-item';
      d.textContent = item;
      box.appendChild(d);
    }
  }

  async function loadMail() {
    const res = await sendB1(`LIST:mail:${state.mailPage}`);
    const box = el('mail-list');
    box.innerHTML = '';
    if (!res.ok || !res.payload) return;
    for (const item of res.payload.split('|')) {
      const m = item.match(/^(\d+)([*_])(.*)$/);
      const d = document.createElement('div');
      d.className = 'card-item clickable';
      d.textContent = item;
      if (m) {
        d.onclick = async () => {
          const r = await sendB1(`READ:mail:${m[1]}`);
          el('mail-reader').textContent = r.payload;
        };
      }
      box.appendChild(d);
    }
  }

  async function loadGames() {
    const res = await sendB1('LIST:games:1');
    const box = el('games-list');
    box.innerHTML = '';
    if (!res.ok || !res.payload) {
      box.textContent = 'No active matches yet.';
      return;
    }
    for (const item of res.payload.split('|')) {
      const m = item.match(/^([ck])(\d+)([*_])([^:]+):(\d+)$/);
      const d = document.createElement('div');
      d.className = 'card-item clickable';
      d.textContent = item;
      if (m) {
        const [, kind, id, turnMark, opp, st] = m;
        d.textContent = `${kind === 'c' ? 'Chess' : 'Checkers'} #${id} vs ${opp} ${turnMark === '*' ? '[YOUR TURN]' : ''} (status=${st})`;
        d.onclick = async () => {
          const r = await sendB1(`GAME_STATE:${kind}:${id}`);
          if (r.ok) applyGamePayload(r.payload);
        };
      }
      box.appendChild(d);
    }
  }

  async function loadHof(kind) {
    const res = await sendB1(`LIST:hof:${kind}`);
    const box = el('hof-list');
    box.innerHTML = '';
    if (!res.ok || !res.payload) return;
    res.payload.split('|').forEach((item, idx) => {
      const d = document.createElement('div');
      d.className = 'card-item';
      d.textContent = `${idx + 1}. ${item}`;
      box.appendChild(d);
    });
  }

  // ── Event Bindings ─────────────────────────────────────────────────────
  el('sel-target').onchange = (ev) => {
    state.selectedPkHex = ev.target.value;
    forgetRoom();
    refreshRoomSelect();
    el('btn-hello').disabled = !state.selectedPkHex;
  };
  el('btn-ble').onclick = () => connectBle().catch((e) => appendLog('line-err', e.message));
  el('btn-serial').onclick = () => connectSerial().catch((e) => appendLog('line-err', e.message));
  el('btn-demo').onclick = startDemo;
  el('btn-hello').onclick = doHello;

  el('sel-theme').onchange = (ev) => {
    document.body.classList.remove('theme-amber', 'theme-cga');
    if (ev.target.value === 'amber') document.body.classList.add('theme-amber');
    if (ev.target.value === 'cga') document.body.classList.add('theme-cga');
  };
  el('btn-scanlines').onclick = () => {
    state.scanlines = !state.scanlines;
    document.body.classList.toggle('scanlines', state.scanlines);
    el('btn-scanlines').textContent = `CRT: ${state.scanlines ? 'ON' : 'OFF'}`;
  };
  el('btn-sound').onclick = () => {
    state.soundOn = !state.soundOn;
    el('btn-sound').textContent = `SFX: ${state.soundOn ? 'ON' : 'OFF'}`;
  };
  el('btn-lang').onclick = async () => {
    state.lang = state.lang === 'en' ? 'es' : 'en';
    if (state.transportMode !== 'none') {
      await sendB1(`PROFILE:lang:${state.lang}`).catch(() => {});
      doHello();
    }
  };

  document.querySelectorAll('#nav-tabs button').forEach((btn) => {
    btn.onclick = () => {
      document.querySelectorAll('#nav-tabs button').forEach((b) => b.classList.remove('active-tab'));
      btn.classList.add('active-tab');
      const target = btn.dataset.tab;
      document.querySelectorAll('.tab-view').forEach((v) => v.classList.toggle('hidden', v.id !== `tab-${target}`));
    };
  });

  el('btn-send-cmd').onclick = () => {
    const v = el('txt-cmd').value.trim();
    if (!v) return;
    el('txt-cmd').value = '';
    sendBbsRaw(v).catch((e) => appendLog('line-err', e.message));
  };
  el('txt-cmd').onkeydown = (ev) => {
    if (ev.key === 'Enter') el('btn-send-cmd').click();
  };
  el('btn-auth').onclick = () => {
    const pw = window.prompt('BBS private password / pass:');
    if (pw) sendB1(`PASS:${pw}`).catch((e) => appendLog('line-err', e.message));
  };
  el('btn-clear-log').onclick = () => { el('terminal-log').innerHTML = ''; };

  el('btn-load-boards').onclick = () => loadBoards().catch((e) => appendLog('line-err', e.message));
  el('btn-board-prev').onclick = () => { if (state.activeBoardPage > 1) { state.activeBoardPage--; loadBoardPosts(); } };
  el('btn-board-next').onclick = () => { state.activeBoardPage++; loadBoardPosts(); };
  el('btn-post-submit').onclick = async () => {
    const txt = el('txt-post').value.trim();
    if (!txt) return;
    await sendB1(`POST:${state.activeBoardId}:${txt}`);
    el('txt-post').value = '';
    loadBoardPosts();
  };

  el('btn-load-mail').onclick = () => loadMail().catch((e) => appendLog('line-err', e.message));
  el('btn-mail-prev').onclick = () => { if (state.mailPage > 1) { state.mailPage--; loadMail(); } };
  el('btn-mail-next').onclick = () => { state.mailPage++; loadMail(); };
  el('btn-mail-send').onclick = async () => {
    const to = el('txt-mail-to').value.trim();
    const body = el('txt-mail-body').value.trim();
    if (!to || !body) return;
    await sendB1(`MAIL_SEND:${to}:${body}`);
    el('txt-mail-body').value = '';
    loadMail();
  };

  el('btn-load-games').onclick = () => loadGames().catch((e) => appendLog('line-err', e.message));
  el('btn-new-game').onclick = async () => {
    const k = el('sel-new-kind').value;
    const opp = el('txt-new-opp').value.trim() || 'bot';
    const side = el('sel-new-side').value;
    const res = await sendB1(`GAME_NEW:${k}:${opp}:${side}`);
    if (res.ok) {
      const kv = parseKvPayload(res.payload);
      if (kv.id) {
        const sr = await sendB1(`GAME_STATE:${k === 'ck' ? 'ck' : 'chess'}:${kv.id}`);
        if (sr.ok) applyGamePayload(sr.payload);
      }
      loadGames();
    }
  };
  el('btn-game-refresh').onclick = async () => {
    if (!state.activeGame) return;
    const sr = await sendB1(`GAME_STATE:${state.activeGame.kind}:${state.activeGame.id}`);
    if (sr.ok) applyGamePayload(sr.payload);
  };
  el('btn-game-resign').onclick = async () => {
    if (!state.activeGame) return;
    await sendB1(`GAME_RESIGN:${state.activeGame.kind}:${state.activeGame.id}`);
    loadGames();
  };
  el('btn-send-move').onclick = () => playMove(el('txt-manual-move').value.trim());
  el('btn-clear-sel').onclick = () => {
    state.clickSquares = [];
    el('txt-manual-move').value = '';
    renderActiveBoard();
  };

  document.querySelectorAll('.door-btn').forEach((btn) => {
    btn.onclick = async () => {
      const r = await sendB1(`DOOR:${btn.dataset.door}:${btn.dataset.arg}`);
      el('door-output').textContent = r.payload;
    };
  });
  el('btn-wordle').onclick = async () => {
    const r = await sendB1(`DOOR:wordle:${el('txt-wordle').value.trim()}`);
    el('door-output').textContent = r.payload;
  };
  el('btn-hangman').onclick = async () => {
    const r = await sendB1(`DOOR:hangman:${el('txt-hangman').value.trim()}`);
    el('door-output').textContent = r.payload;
  };

  el('btn-hof-doors').onclick = () => loadHof('doors');
  el('btn-hof-chess').onclick = () => loadHof('chess');
  el('btn-hof-ck').onclick = () => loadHof('ck');
  el('btn-load-users').onclick = async () => {
    const res = await sendB1('LIST:users:1');
    const box = el('users-list');
    box.innerHTML = '';
    if (!res.ok || !res.payload) return;
    res.payload.split('|').forEach((u) => {
      const d = document.createElement('div');
      d.className = 'card-item';
      d.textContent = u;
      box.appendChild(d);
    });
  };

  el('btn-load-buls').onclick = async () => {
    const res = await sendB1('LIST:bulletins:1');
    const box = el('buls-list');
    box.innerHTML = '';
    if (!res.ok || !res.payload) return;
    res.payload.split('|').forEach((item) => {
      const [id] = item.split(':');
      const d = document.createElement('div');
      d.className = 'card-item clickable';
      d.textContent = item;
      d.onclick = async () => {
        const r = await sendB1(`READ:bulletin:${id}`);
        el('bul-reader').textContent = r.payload;
      };
      box.appendChild(d);
    });
  };

  el('btn-load-wall').onclick = async () => {
    const res = await sendB1('LIST:wall:1');
    const box = el('wall-list');
    box.innerHTML = '';
    if (!res.ok || !res.payload) return;
    res.payload.split('|').forEach((w) => {
      const d = document.createElement('div');
      d.className = 'card-item';
      d.textContent = w;
      box.appendChild(d);
    });
  };

  el('btn-wall-post').onclick = async () => {
    const t = el('txt-wall').value.trim();
    if (!t) return;
    const res = await sendB1(`WALL_POST:${t}`);
    if (!res.ok) { appendLog('line-err', `Wall: ${res.payload}`); return; }
    el('txt-wall').value = '';
    el('btn-load-wall').click();
  };

  el('btn-load-polls').onclick = async () => {
    const res = await sendB1('LIST:polls:1');
    const box = el('poll-box');
    box.innerHTML = '';
    if (!res.ok || !res.payload) { box.textContent = 'No polls.'; return; }
    const [pid, q, optsStr] = res.payload.split(':');
    const title = document.createElement('div');
    title.textContent = `#${pid}: ${q}`;
    box.appendChild(title);
    const row = document.createElement('div');
    row.className = 'flex-row';
    row.style.marginTop = '6px';
    (optsStr || '').split(',').forEach((o) => {
      const idx = o.split('=')[0];
      const b = document.createElement('button');
      b.type = 'button';
      b.textContent = o;
      b.onclick = async () => {
        const res = await sendB1(`POLL_VOTE:${pid}:${idx}`);
        if (!res.ok) appendLog('line-err', `Vote: ${res.payload}`);
        el('btn-load-polls').click();
      };
      row.appendChild(b);
    });
    box.appendChild(row);
  };

  el('btn-load-node').onclick = async () => {
    const res = await sendB1('NODE');
    const kv = parseKvPayload(res.payload);
    el('node-stats').textContent = JSON.stringify(kv, null, 2);
  };

  let newsPage = 1;
  async function loadFeeds() {
    const wx = await sendB1('FEEDS:weather');
    if (wx.ok) {
      const kv = parseKvPayload(wx.payload);
      el('feeds-weather').textContent = kv.valid === '1'
        ? `${kv.loc}: ${(Number(kv.t) / 10).toFixed(1)} C | Hum ${kv.hum}% | Wind ${(Number(kv.wind) / 10).toFixed(1)} km/h | WMO ${kv.wmo} | Precip ${kv.prec}%${kv.old === '1' ? ' [STALE]' : ''}`
        : 'No weather data.';
    }
    const sol = await sendB1('FEEDS:solar');
    if (sol.ok) {
      const kv = parseKvPayload(sol.payload);
      el('feeds-solar').textContent = kv.valid === '1'
        ? `SFI ${kv.sfi} | SN ${kv.sn} | A=${kv.a} K=${kv.k} X=${kv.x}\n80-40m: ${kv.b80} | 20-17m: ${kv.b20} | 15-10m: ${kv.b15}${kv.old === '1' ? ' [STALE]' : ''}`
        : 'No solar data.';
    }
    const nw = await sendB1(`FEEDS:news:${newsPage}`);
    if (nw.ok) {
      el('feeds-news').textContent = nw.payload;
    }
  }
  el('btn-load-feeds').onclick = () => loadFeeds().catch((e) => appendLog('line-err', e.message));
  el('btn-news-prev').onclick = () => { if (newsPage > 1) { newsPage--; loadFeeds().catch(() => {}); } };
  el('btn-news-next').onclick = () => { newsPage++; loadFeeds().catch(() => {}); };

  let nextMediaRequestAt = 0;

  async function sendMedia(cmd) {
    // The repeater replenishes one shared reply token every four seconds.
    const peer = state.selectedPkHex;
    const now = performance.now();
    const scheduled = Math.max(now, nextMediaRequestAt);
    nextMediaRequestAt = scheduled + 4000;
    if (scheduled > now) await new Promise(resolve => setTimeout(resolve, scheduled - now));
    if (peer !== state.selectedPkHex) throw new Error('BBS changed during transfer');
    return sendB1(cmd);
  }

  async function loadMediaList() {
    const entries = [];
    let pages = 1;
    for (let pg = 1; pg <= pages; pg++) {
      const res = await sendMedia(`MEDIA_LIST:${pg}`);
      if (!res.ok) break;
      pages = Number(res.pageStr.split('/')[1]) || 1;
      if (res.payload) entries.push(...res.payload.split('|'));
    }
    const box = el('media-list');
    box.innerHTML = '';
    if (!entries.length) {
      box.textContent = 'No media stored.';
      return;
    }
    for (const entry of entries) {
      const [id, kind, sz, ch, ...titleParts] = entry.split(':');
      const d = document.createElement('div');
      d.className = 'card-item clickable';
      d.textContent = `#${id} [${kind}] ${titleParts.join(':')} (${sz} B, ${ch} ch)`;
      d.onclick = () => downloadMedia(Number(id));
      box.appendChild(d);
    }
  }

  let mediaUrl = null;

  function showMediaBlob(target, bytes) {
    if (mediaUrl) URL.revokeObjectURL(mediaUrl);
    mediaUrl = URL.createObjectURL(new Blob([bytes]));
    el(target).src = mediaUrl;
    el(target).classList.remove('hidden');
  }

  async function downloadMedia(id) {
    el('lbl-media-status').textContent = `Fetching #${id}...`;
    const infoRes = await sendMedia(`MEDIA_INFO:${id}`);
    if (!infoRes.ok) { el('lbl-media-status').textContent = infoRes.payload; return; }
    const kv = parseKvPayload(infoRes.payload);
    const totalChunks = Number(kv.ch || 1);
    const parts = [];
    let totalLen = 0;
    for (let c = 1; c <= totalChunks; c++) {
      el('lbl-media-status').textContent = `#${id}: chunk ${c}/${totalChunks}`;
      const chRes = await sendMedia(`MEDIA_GET:${id}:${c}`);
      if (!chRes.ok) { el('lbl-media-status').textContent = chRes.payload; return; }
      const raw = b64ToBytes(chRes.payload);
      parts.push(raw);
      totalLen += raw.length;
    }
    const full = new Uint8Array(totalLen);
    let off = 0;
    for (const p of parts) { full.set(p, off); off += p.length; }
    const crc = crc16Ccitt(full).toString(16).padStart(4, '0');
    const crcOk = !kv.crc || crc === kv.crc.toLowerCase();
    el('lbl-media-status').textContent = `#${id} done (${totalLen} B, CRC=${crc} ${crcOk ? 'OK' : 'MISMATCH'})`;

    el('media-img').classList.add('hidden');
    el('media-aud').classList.add('hidden');
    if (kv.k === 'ansi') {
      el('media-viewer').textContent = new TextDecoder().decode(full);
    } else if (kv.k === 'img') {
      el('media-viewer').textContent = `${kv.t} (${totalLen} B)`;
      showMediaBlob('media-img', full);
    } else {
      el('media-viewer').textContent = `${kv.t} audio (${totalLen} B)`;
      showMediaBlob('media-aud', full);
    }
  }

  el('btn-load-media').onclick = () => loadMediaList().catch((e) => appendLog('line-err', e.message));
  el('btn-media-upload').onclick = async () => {
    try {
      const kind = el('sel-media-kind').value;
      const title = (el('txt-media-title').value.trim() || 'upload').replace(/[:|;=]/g, '-');
      const fileInput = el('file-media');
      let bytes;
      if (fileInput.files && fileInput.files[0]) {
        bytes = new Uint8Array(await fileInput.files[0].arrayBuffer());
      } else {
        bytes = new TextEncoder().encode(el('txt-media-ansi').value);
      }
      if (!bytes.length || bytes.length > 4096) {
        el('lbl-media-status').textContent = 'Size must be 1..4096 B';
        return;
      }
      const crcHex = crc16Ccitt(bytes).toString(16).padStart(4, '0');
      const startRes = await sendMedia(`MEDIA_PUT_START:${kind}:${bytes.length}:${crcHex}:${title}`);
      if (!startRes.ok) { el('lbl-media-status').textContent = startRes.payload; return; }
      const kv = parseKvPayload(startRes.payload);
      const slot = Number(kv.slot);
      const totCh = Number(kv.ch);
      for (let c = 1; c <= totCh; c++) {
        el('lbl-media-status').textContent = `Uploading ${c}/${totCh}...`;
        const b64 = bytesToB64(bytes.slice((c - 1) * 64, c * 64));
        const putRes = await sendMedia(`MEDIA_PUT_CHUNK:${slot}:${c}:${b64}`);
        if (!putRes.ok) { el('lbl-media-status').textContent = putRes.payload; return; }
      }
      const endRes = await sendMedia(`MEDIA_PUT_END:${slot}`);
      el('lbl-media-status').textContent = endRes.ok ? `Uploaded ${endRes.payload}` : endRes.payload;
      if (endRes.ok) loadMediaList();
    } catch (e) {
      appendLog('line-err', e.message);
    }
  };

  // ── Rooms Tab (Local BBS Room + Direct Mesh Rooms) ─────────────────────
  function appendRoomLog(cls, roomPk, author, ts, text) {
    const log = el('room-log');
    if (!log) return;
    const div = document.createElement('div');
    div.className = cls;
    const tStr = ts ? new Date(ts * 1000).toTimeString().slice(0, 8) : new Date().toTimeString().slice(0, 8);
    div.textContent = `[${tStr}] [${roomPk.slice(0, 8)}] @${author}: ${text}`;
    log.appendChild(div);
    log.scrollTop = log.scrollHeight;
  }

  function refreshRoomSelect() {
    const sel = el('sel-room-target');
    if (!sel) return;
    const prev = sel.value;
    sel.innerHTML = '';
    const localOpt = document.createElement('option');
    localOpt.value = 'local-bbs';
    localOpt.textContent = 'Local BBS Room (@B1:ROOM_*)';
    sel.appendChild(localOpt);
    for (const c of state.contacts) {
      if (c.type === ADV_TYPE_ROOM) {
        const opt = document.createElement('option');
        opt.value = `mesh:${c.pkHex}`;
        opt.textContent = `Mesh Room: ${c.name} (${c.pkHex.slice(0, 8)})`;
        sel.appendChild(opt);
      }
    }
    for (const r of state.bbsKnownRooms) {
      if (!state.contacts.some((c) => c.pkHex === r.pkHex)) {
        const opt = document.createElement('option');
        opt.value = `dir:${r.pkHex}`;
        opt.textContent = `Heard (${r.kind}): ${r.name} (${r.pkHex.slice(0, 8)}, ${r.hops}h)`;
        sel.appendChild(opt);
      }
    }
    if (prev && Array.from(sel.options).some((o) => o.value === prev)) {
      sel.value = prev;
    }
  }

  async function syncLocalBbsRoom(incremental = true) {
    const info = await sendB1('ROOM_INFO');
    if (!info.ok) { el('lbl-room-status').textContent = info.payload; return; }
    const kv = parseKvPayload(info.payload);
    if (kv.on === '0') { el('lbl-room-status').textContent = 'Local BBS Room is off.'; return; }
    el('lbl-room-status').textContent = `${kv.n} [${kv.acc}] posts=${kv.cnt} cli=${kv.cl}`;
    const arg = (incremental && state.roomLastTs > 0) ? `s=${state.roomLastTs}` : '1';
    const res = await sendB1(`ROOM_READ:${arg}`);
    if (!res.ok) { el('lbl-room-status').textContent = res.payload; return; }
    if (!res.payload) return;
    for (const item of res.payload.split('|')) {
      const at = item.indexOf('@');
      const col = item.indexOf(':', at + 1);
      if (at > 0 && col > at) {
        const ts = Number(item.slice(0, at)) || 0;
        const author = item.slice(at + 1, col);
        const text = item.slice(col + 1);
        if (ts > state.roomLastTs) state.roomLastTs = ts;
        appendRoomLog('line-rx', kv.pk || 'local', author, ts, text);
      }
    }
  }

  el('btn-rooms-discover').onclick = async () => {
    try {
      const rooms = [];
      let failed = '';
      let pages = 1;
      for (let page = 1; page <= pages; page++) {
        const res = await sendB1(`LIST:rooms:${page}`).catch((e) => ({ ok: false, payload: e.message }));
        if (!res.ok) { failed = res.payload; break; }  // keep the pages already read
        pages = Number(res.pageStr.split('/')[1]) || 1;
        for (const item of res.payload ? res.payload.split('|') : []) {
          const p = item.split(':');
          if (p.length >= 5) {
            rooms.push({ kind: p[0], pkHex: p[1], name: p[2], age: Number(p[3]), hops: Number(p[4]) });
          }
        }
      }
      if (failed && !rooms.length) { el('lbl-room-status').textContent = failed; return; }
      state.bbsKnownRooms = rooms;
      refreshRoomSelect();
      el('lbl-room-status').textContent = `Discovered ${rooms.length} room(s).${failed ? ` Incomplete: ${failed}` : ''}`;
    } catch (e) {
      appendLog('line-err', e.message);
    }
  };

  el('btn-room-auth').onclick = async () => {
    try {
      const target = el('sel-room-target').value;
      const pw = el('txt-room-pass').value;
      if (target === 'local-bbs') {
        const res = await sendB1(`ROOM_AUTH:${pw}`);
        el('lbl-room-status').textContent = res.ok ? 'Local room authenticated.' : res.payload;
        if (res.ok) await syncLocalBbsRoom(false);
        return;
      }
      if (target.startsWith('dir:')) {
        el('lbl-room-status').textContent = 'Add this room to Companion contacts first to login directly.';
        return;
      }
      const pkHex = target.slice(5);
      const contact = state.contacts.find((c) => c.pkHex === pkHex);
      if (!contact || !contact.pkFullHex) {
        el('lbl-room-status').textContent = 'Full 32-byte key required (sync contacts with full mode).';
        return;
      }
      const pk = bytesFromHex(contact.pkFullHex);
      const pwBytes = new TextEncoder().encode(pw);
      const frame = new Uint8Array(1 + 32 + pwBytes.length);
      frame[0] = CMD_SEND_LOGIN;
      frame.set(pk.slice(0, 32), 1);
      frame.set(pwBytes, 33);
      await sendCompanionFrame(frame);
      el('lbl-room-status').textContent = `Login sent to ${pkHex.slice(0, 8)}...`;
    } catch (e) {
      appendLog('line-err', e.message);
    }
  };

  el('btn-room-sync').onclick = () => {
    const target = el('sel-room-target').value;
    if (target === 'local-bbs') {
      syncLocalBbsRoom(true).catch((e) => appendLog('line-err', e.message));
    } else {
      el('btn-room-auth').click();
    }
  };

  el('btn-room-send').onclick = async () => {
    try {
      const target = el('sel-room-target').value;
      const msg = el('txt-room-msg').value.trim();
      if (!msg) return;
      if (target === 'local-bbs') {
        const res = await sendB1(`ROOM_POST:${msg}`);
        if (!res.ok) { el('lbl-room-status').textContent = res.payload; return; }
        el('txt-room-msg').value = '';
        await syncLocalBbsRoom(true);
        return;
      }
      if (target.startsWith('dir:')) {
        el('lbl-room-status').textContent = 'Direct mesh chat requires the room in Companion contacts.';
        return;
      }
      const pkHex = target.slice(5);
      const pk = bytesFromHex(pkHex);
      const txtBytes = new TextEncoder().encode(msg);
      const frame = new Uint8Array(13 + txtBytes.length);
      const ts = Math.floor(Date.now() / 1000);
      frame[0] = CMD_SEND_TXT_MSG;
      frame[1] = 0x00; // TXT_TYPE_PLAIN
      frame[2] = 0x00;
      frame[3] = ts & 0xff;
      frame[4] = (ts >> 8) & 0xff;
      frame[5] = (ts >> 16) & 0xff;
      frame[6] = (ts >> 24) & 0xff;
      frame.set(pk.slice(0, 6), 7);
      frame.set(txtBytes, 13);
      await sendCompanionFrame(frame);
      appendRoomLog('line-tx', pkHex, 'Me', ts, msg);
      el('txt-room-msg').value = '';
    } catch (e) {
      appendLog('line-err', e.message);
    }
  };

  refreshRoomSelect();
})();
