# ZephCore Retro CRT BBS Web Client

Zero-build static PWA (`index.html`, `style.css`, `app.js`, `manifest.json`) for interacting with a ZephCore Repeater BBS over `@B1:` or classic `TEXT` commands.

## Usage

Serve locally (required by Web Bluetooth and Web Serial APIs):

```bash
python3 -m http.server 8090 --directory zephcore/tools/retro_bbs_web
```

Open `http://localhost:8090` in Chrome/Edge/Bluefy:

- **BLE Modem**: Connects directly to the Companion's secondary BBS Modem GATT service (`7a657068-6262-5300-8000-00805f9b34fb`, RX `...5301`, TX `...5302`) while leaving the primary Nordic UART Service free for the official MeshCore app, or falls back to standard NUS (`6e400001-...`).
- **USB Serial**: Connects to a MeshCore Companion over USB CDC-ACM using `<` / `>` length-prefixed framing.
- **Offline Demo**: Simulates a `@B1:` Repeater BBS locally in the browser for testing the CRT UI, graphical Chess/Checkers boards, and Door games without hardware.
