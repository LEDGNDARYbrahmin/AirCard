# AirCard

Turn any ESP32 into an instant **wireless digital business card and pocket website** — complete with **AirCard Studio**, a minimal browser builder and 1-click USB flasher so anyone can design, customize, and flash their own card or micro-site without installing ESP-IDF.

---

## Features

- **Zero-Router WiFi SoftAP** — Boots into an open (or WPA2 password-protected) WiFi Access Point.
- **Automatic Captive Portal** — Custom UDP DNS responder (`main/dns_server.c`) opens your AirCard automatically on Android, iOS, macOS, and Windows.
- **AirCard Studio (`docs/`)** — Minimal browser builder with **6 templates** (Business Card with offline `.vcf` Save Contact, Minimal Portfolio, Link Hub, Event Pass, Guest WiFi Welcome, Product Launch), light/warm/dark themes, and Raw HTML mode.
- **Offline Scannable QR Codes** — Bakes crisp vector `<svg>` QR codes directly into your flashed page (Custom URL, WiFi Auto-Connect, or MECARD Contact).
- **Dynamic Runtime Config (`MWEB` Bundle & `config.json`)** — Customize WiFi SSID, password, and `.local` hostname straight from the browser with zero C recompilation.
- **1-Click WebSerial USB Flashing** — Uses `esptool-js` in Chrome/Edge to write your custom site bundle to `0x190000` in seconds.

---

## Project Structure

```text
.
├── CMakeLists.txt          # ESP-IDF project & SPIFFS image build config
├── partitions.csv          # Custom partition table (factory 1.5 MB + storage 448 KB)
├── sdkconfig.defaults      # LWIP sockets, mDNS, and custom partition defaults
├── dependencies.lock       # ESP-IDF managed component lockfile (mdns, qrcode)
├── main/
│   ├── main.c              # WiFi AP, MWEB/SPIFFS loader, HTTP server, QR API
│   ├── dns_server.c/.h     # Captive portal wildcard DNS server (UDP:53)
│   ├── wifi_config.h       # Fallback default AP SSID, password, and mDNS hostname
│   └── idf_component.yml   # Component dependencies (espressif/mdns, espressif/qrcode)
├── data/
│   └── index.html          # Default hosted page bundled into SPIFFS
└── docs/
    ├── index.html          # AirCard Studio (Website Builder + WebSerial Flasher)
    └── aircard-icon.png    # AirCard brand icon & favicon
```

---

## Flash Partition Layout (`partitions.csv`)

| Partition | Type | Offset | Size | Purpose |
| --- | --- | --- | --- | --- |
| `nvs` | `data/nvs` | `0x9000` | 24 KB | Non-volatile WiFi & system storage |
| `phy_init` | `data/phy` | `0xf000` | 4 KB | RF calibration data |
| `factory` | `app/factory` | `0x10000` | 1.5 MB | AirCard ESP-IDF firmware |
| `storage` | `data/spiffs` | `0x190000` | 448 KB | Hosted `index.html` & `config.json` (`MWEB` bundle or SPIFFS) |

---

## Build & Flash Firmware (ESP-IDF v5.0+)

```bash
# 1. Clone the repository
git clone https://github.com/LEDGNDARYbrahmin/AirCard.git
cd AirCard

# 2. Set your target chip (e.g. esp32c6, esp32s3, esp32c3, esp32)
idf.py set-target esp32c6

# 3. Build firmware
idf.py build

# 4. Flash once over USB
idf.py -p <PORT> flash monitor
```

Once flashed, open **AirCard Studio** (`docs/index.html`) anytime in Chrome/Edge to redesign your card, update your WiFi name, and flash straight to `0x190000` over USB.

---

## License

Licensed under the [MIT License](LICENSE). Design, customize, flash, and share your own AirCard!
