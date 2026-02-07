# Thermostat Tools

Command-line tools for controlling Midea-based thermostats locally.

## Overview

| Tool | Purpose |
|------|---------|
| `thermostat_api` | HTTP API daemon for Home Assistant integration |
| `thermostat_control` | CLI tool for direct thermostat control |
| `thermostat_state` | Read-only state query tool |

## Building

All tools are written in C and designed for cross-compilation to ARM Linux.

### Prerequisites

- **zig** compiler (recommended for cross-compilation)
  ```bash
  # macOS
  brew install zig

  # Linux
  # Download from https://ziglang.org/download/
  ```

### Cross-Compile for Thermostat

```bash
# Build all tools
zig cc -target arm-linux-musleabihf -static -o thermostat_api thermostat_api.c
zig cc -target arm-linux-musleabihf -static -o thermostat_control thermostat_control.c
zig cc -target arm-linux-musleabihf -static -o thermostat_state thermostat_state.c
```

The `-static` flag creates a standalone binary with no external dependencies, ensuring compatibility with the thermostat's limited glibc.

## Deployment

```bash
# Connect to thermostat via ADB
adb connect <thermostat-ip>:5555

# Push binaries
adb push thermostat_api /tmp/
adb push thermostat_control /tmp/
adb push thermostat_state /tmp/

# Make executable
adb shell "chmod +x /tmp/thermostat_*"
```

## thermostat_api

HTTP API daemon that exposes thermostat state and control via REST endpoints.

### Usage

```bash
./thermostat_api              # Run on default port 8080
./thermostat_api -p 8888      # Run on custom port
./thermostat_api -d           # Daemonize (run in background)
```

### Endpoints

| Method | Endpoint | Description |
|--------|----------|-------------|
| GET | `/api/state` | Returns current thermostat state as JSON |
| POST | `/api/control` | Set mode and temperature |
| GET | `/health` | Health check |

### Control API

Both `mode` and `temperature` are required for reliable operation:

```bash
# Set to cooling at 72°F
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

## thermostat_control

CLI tool for direct thermostat control via IPC.

### Usage

```bash
./thermostat_control status                  # Show queue status
./thermostat_control test                    # Test IPC connection
./thermostat_control set-temp 72             # Set temperature to 72°F
./thermostat_control set-temp 72 --dry-run   # Preview without sending
./thermostat_control set-mode 2              # Set to cooling mode
./thermostat_control set-mode 1              # Set to heating mode
```

### Commands

| Command | Description |
|---------|-------------|
| `status` | Show message queue status |
| `test` | Test IPC connection (safe, read-only) |
| `set-temp TEMP` | Set temperature setpoint (60-86°F) |
| `set-mode MODE` | Set HVAC mode (1=heat, 2=cool) |

### Dry Run

Add `--dry-run` to any command to preview the message without sending it:

```bash
./thermostat_control set-temp 72 --dry-run
```

This shows the exact bytes that would be sent, useful for debugging.

## thermostat_state

Read-only tool that queries current thermostat state from log files.

### Usage

```bash
./thermostat_state           # Output as JSON (default)
./thermostat_state --json    # Output as JSON
./thermostat_state --text    # Output as plain text
```

### Example Output

**JSON format:**
```json
{
  "current_temp": 66.3,
  "humidity": 37.9,
  "mode": "heat",
  "mode_id": 1,
  "heat_setpoint": 70,
  "cool_setpoint": 69,
  "cool_limit": 80,
  "fan_mode": 0,
  "compressor_running": false,
  "wifi_connected": true,
  "wifi_rssi": 34,
  "last_update": "2024-01-15 10:30:45.123"
}
```

**Text format:**
```
=== Thermostat State ===
Current Temp:    66.3°F
Humidity:        37.9%
Mode:            heat (1)
Heat Setpoint:   70°F
Cool Setpoint:   69°F
Cool Limit:      80°F
Fan Mode:        0
Compressor:      Off
WiFi:            Connected (RSSI: 34)
Last Update:     2024-01-15 10:30:45.123
```

## How It Works

### IPC Communication

The tools communicate with `dev_app` via System V Message Queues:

```
┌──────────────────┐     ┌─────────────┐     ┌─────────────┐
│ thermostat_api   │────▶│  dev_msg    │────▶│   dev_app   │
│ (our HTTP API)   │ IPC │  queue      │     │  (control)  │
└──────────────────┘     └─────────────┘     └─────────────┘
```

### Message Format

Messages use the msmart frame format (same as the NetHome Plus app):

```
IPC Message:
  mtype:      1 (System V message type)
  offset 0-3: reserved (0)
  offset 4-7: event_type = 196608 (0x30000)
  offset 8-11: frame_size
  offset 12+: msmart frame data
```

### Temperature Encoding

Temperature is encoded as: `byte = temperature_fahrenheit * 2 + 50`

Examples:
- 68°F → 186 (0xBA)
- 70°F → 190 (0xBE)
- 72°F → 194 (0xC2)

### Control Order

For reliable operation, temperature is sent first, then mode (with 500ms delay). This ensures both the internal state and physical display update correctly.

## Safety Notes

- **State reading** is independent and read-only
- **Temperature control** uses the same IPC format as the NetHome Plus app
- Stopping the tools doesn't affect thermostat operation
- Physical controls and mobile app continue to work normally

## Troubleshooting

### IPC Connection Failed

```
msgget failed: No such file or directory
```

The message queue doesn't exist. Verify `dev_app` is running:
```bash
adb shell "ps | grep dev_app"
```

### Permission Denied

```
msgsnd failed: Permission denied
```

Queue permissions issue. Check queue permissions:
```bash
adb shell "ipcs -q"
```

### State Returns Zeros

The state tool reads from log files. If values are zero:
1. Wait for log rotation (logs update every few seconds)
2. Check if logs exist: `adb shell "ls -la /tmp/.lastlog*"`
3. Touch the thermostat to trigger log activity

## License

Public Domain (Unlicense) - See [LICENSE](../LICENSE)
