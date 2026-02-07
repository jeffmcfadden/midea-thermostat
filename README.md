# Midea Thermostat Local Control

Local control for Midea-based smart thermostats (AC Pro, and likely others using the Midea platform) without cloud dependency.

<p align="center">
  <img src="assets/unit.jpg" alt="AC Pro Thermostat" width="300">
  <img src="assets/box.jpg" alt="Smart Thermostat TL04-1 Box" width="300">
</p>

## Overview

This project reverse-engineers the IPC (Inter-Process Communication) protocol used by Midea-based thermostats to enable fully local control. The result is an HTTP API that can integrate with Home Assistant or any other home automation system.

### Supported Devices

- **AC Pro** thermostats (acpro.com) - Model TL04-1
- Other Midea-platform thermostats using the **NetHome Plus** app
- Devices running **Tina Linux** (Allwinner R528 SoC)

### Features

- **Local HTTP API** - No cloud required after initial setup
- **Read thermostat state** - Temperature, humidity, mode, setpoint
- **Control thermostat** - Set mode (heat/cool) and temperature
- **Home Assistant integration** - Custom component included

### ADB Access

These thermostats ship with Android Debug Bridge (ADB) enabled on port 5555 with no authentication. This provides full root shell access to anyone on your network. (You may want to block internet access to the thermostat to prevent firmware updates from closing this access.)

## Quick Start

### Prerequisites

1. **ADB access** to your thermostat (typically port 5555, no authentication)
2. **zig** compiler for cross-compilation (`brew install zig` on macOS)

### Build and Deploy

```bash
# Clone this repository
git clone <repo-url>
cd midea-thermostat-local

# Build the API daemon
cd tools
zig cc -target arm-linux-musleabihf -static -o thermostat_api thermostat_api.c

# Deploy to thermostat
adb connect <thermostat-ip>:5555
adb push thermostat_api /tmp/
adb shell "chmod +x /tmp/thermostat_api && /tmp/thermostat_api -d"

# Verify it's running
curl http://<thermostat-ip>:8080/health
```

### API Usage

```bash
# Get current state
curl http://<thermostat-ip>:8080/api/state

# Set to cooling at 72°F (both mode and temperature required)
curl -X POST http://<thermostat-ip>:8080/api/control \
     -H 'Content-Type: application/json' \
     -d '{"mode": 2, "temperature": 72}'

# Set to heating at 68°F
curl -X POST http://<thermostat-ip>:8080/api/control \
     -H 'Content-Type: application/json' \
     -d '{"mode": 1, "temperature": 68}'
```

**Mode values:** 1=heat, 2=cool
**Temperature range:** 60-86°F

### Example State Response

```json
{
  "current_temp": 69.1,
  "humidity": 35.8,
  "mode": "cool",
  "mode_id": 2,
  "setpoint": 72,
  "heat_limit": 70,
  "cool_limit": 80,
  "fan_mode": 0,
  "compressor_running": false,
  "wifi_connected": true,
  "wifi_rssi": 35,
  "last_update": "2024-01-15 10:30:45.123"
}
```

## Documentation

| Document | Description |
|----------|-------------|
| [docs/PROTOCOL.md](docs/PROTOCOL.md) | IPC protocol details, message formats, frame structures |
| [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) | System architecture, data flow diagrams |
| [tools/README.md](tools/README.md) | Tool descriptions and build instructions |
| [homeassistant/README.md](homeassistant/README.md) | Home Assistant integration setup |

## Project Structure

```
.
├── README.md                 # This file
├── LICENSE                   # Public domain (Unlicense)
├── assets/
│   ├── unit.jpg             # Photo of installed thermostat
│   └── box.jpg              # Product packaging (Model TL04-1)
├── docs/
│   ├── PROTOCOL.md          # IPC and message protocol documentation
│   └── ARCHITECTURE.md      # System architecture and data flow
├── tools/
│   ├── README.md            # Tool documentation
│   ├── thermostat_api.c     # HTTP API daemon (main tool)
│   ├── thermostat_control.c # CLI control tool
│   └── thermostat_state.c   # State query tool
└── homeassistant/
    └── custom_components/
        └── midea_thermostat/  # Home Assistant integration
```

## How It Works

### Device Architecture

```
┌─────────────┐     ┌─────────────┐     ┌─────────────┐
│   meiju     │────▶│   dev_app   │────▶│  24V HVAC   │
│  (UI/Touch) │ IPC │  (Control)  │UART │  Terminal   │
└─────────────┘     └─────────────┘     └─────────────┘
       │                   │
       │                   │
       ▼                   ▼
┌─────────────┐     ┌─────────────┐
│   msmart    │◀───▶│   deamon    │
│   (Cloud)   │     │ (Watchdog)  │
└─────────────┘     └─────────────┘
```

### Control Path

Our tools inject messages directly into the IPC system, mimicking the cloud control path:

```
thermostat_api → IPC (msmart format) → dev_app → UART → 24V Terminal
```

This is the same path used by the NetHome Plus app via the cloud, so it's well-tested and reliable.

### Key Discovery

The working message format was discovered by capturing traffic from the NetHome Plus app. When the app changes settings, the cloud sends msmart-format frames to the device. By replicating this exact format locally, we achieve cloud-free control.

## Safety Notes

- The API daemon is independent of the thermostat's normal operation
- Stopping the daemon doesn't affect thermostat functionality
- The thermostat continues operating with its last settings
- Physical controls and the mobile app continue to work normally

## Contributing

Contributions welcome! Areas that could use help:

- Testing on other Midea-platform thermostats
- Fan mode control (not yet implemented)
- Schedule/preset control
- Auto mode improvements

## License

Public Domain (Unlicense) - See [LICENSE](LICENSE)

## Acknowledgments

- Reverse engineering done through log analysis and IPC monitoring
- No proprietary code or binaries included
- Protocol documentation based on observed behavior
