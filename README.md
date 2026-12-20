# Micro_Web

Turn any ESP32 into a self-hosted, pocket-sized captive-portal website — complete with a **browser-based Website Builder & WebSerial Flasher** so anyone can design their own portfolio, digital business card, or micro-site and flash it over USB without installing ESP-IDF.

---

## Features

- **Zero-Router WiFi SoftAP** — Boots into an open (or password-protected) WiFi Access Point.
- **Automatic Captive Portal** — Custom UDP DNS responder (`main/dns_server.c`) redirects connected Android, iOS, macOS, and Windows devices straight to your hosted site.
- **SPIFFS Web Storage** — Serves `index.html` and assets directly from a 448 KB SPIFFS partition (`storage` @ `0x190000`).
- **Dynamic Runtime Config (`/data/config.json`)** — Customize the WiFi SSID, password, and mDNS hostname without recompiling C firmware.
- **mDNS Discovery** — Also accessible at `http://portfolio.local` (or your custom hostname) and `http://192.168.4.1`.
- **Live Device Stats API** — JSON telemetry endpoint at `/api/stats` (chip info, free heap, uptime, connected clients).
- **Browser Website Builder & Flasher (`docs/`)** — Visual customizer + live preview + 1-click USB flashing using `esptool-js` over WebSerial.

---

## Project Structure

```text
.
├── CMakeLists.txt          # ESP-IDF project & SPIFFS image build config
├── partitions.csv          # Custom partition table (factory 1.5 MB + SPIFFS 448 KB)
├── sdkconfig.defaults      # LWIP sockets, mDNS, and custom partition defaults
├── dependencies.lock       # ESP-IDF managed component lockfile (mdns, qrcode)
├── main/
│   ├── main.c              # WiFi AP, SPIFFS, HTTP server, /api/stats, config.json loader
│   ├── dns_server.c/.h     # Captive portal wildcard DNS server (UDP:53)
│   ├── wifi_config.h       # Fallback default AP SSID, password, and mDNS hostname
│   └── idf_component.yml   # Component dependencies (espressif/mdns, espressif/qrcode)
├── data/
│   └── index.html          # Default hosted website bundled into SPIFFS
└── docs/                   # Micro_Web visual website builder & WebSerial flasher
```

---

## Flash Partition Layout (`partitions.csv`)

| Partition | Type | Offset | Size | Purpose |
| --- | --- | --- | --- | --- |
| `nvs` | `data/nvs` | `0x9000` | 24 KB | Non-volatile WiFi & system storage |
| `phy_init` | `data/phy` | `0xf000` | 4 KB | RF calibration data |
| `factory` | `app/factory` | `0x10000` | 1.5 MB | Micro_Web ESP-IDF firmware |
| `storage` | `data/spiffs` | `0x190000` | 448 KB | Hosted `index.html` & `config.json` |

---

## Build & Flash from Source (ESP-IDF v5.0+)

```bash
# 1. Clone the repository
git clone https://github.com/LEDGNDARYbrahmin/Micro_Web.git
cd Micro_Web

# 2. Set your target chip (e.g. esp32c6, esp32s3, esp32c3, esp32)
idf.py set-target esp32c6

# 3. Build firmware and SPIFFS web image
idf.py build

# 4. Flash and monitor serial output
idf.py -p <PORT> flash monitor
```

Once booted, connect your phone or laptop to the ESP32's WiFi network and the site will open automatically (or visit `http://192.168.4.1` / `http://portfolio.local`).

---

## License

Open source — customize, flash, and share your own Micro_Web!
