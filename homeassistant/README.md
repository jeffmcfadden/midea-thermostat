# Midea Thermostat Local - Home Assistant Integration

This custom component integrates Midea-based thermostats (like AC Pro) with Home Assistant via a local HTTP API.

## Prerequisites

1. The `thermostat_api` daemon must be running on your thermostat
2. Your Home Assistant instance must be able to reach the thermostat's IP address

### Starting the API Daemon

```bash
# Connect to thermostat via ADB
adb connect <thermostat-ip>:5555

# Start the daemon
adb shell "/tmp/thermostat_api -d"

# Verify it's running
curl http://<thermostat-ip>:8080/health
```

## Installation

### Method 1: Manual Installation

1. Copy the `custom_components/midea_thermostat` folder to your Home Assistant's `custom_components` directory:

```bash
cp -r custom_components/midea_thermostat /path/to/homeassistant/config/custom_components/
```

2. Restart Home Assistant

### Method 2: HACS (Future)

This component may be added to HACS in the future.

## Configuration

Add the following to your `configuration.yaml`:

```yaml
climate:
  - platform: midea_thermostat
    host: <thermostat-ip>
    port: 8080  # Optional, default is 8080
    name: "Thermostat"  # Optional
```

Then restart Home Assistant.

## Features

### Read

- Current temperature
- Current humidity
- HVAC mode (Off, Heat, Cool, Auto)
- Target temperature (single setpoint for Heat/Cool)
- Target temperature range (for Auto mode)
- Compressor status (Heating/Cooling/Idle)
- WiFi status

### Control

- Set target temperature
- Set HVAC mode (Heat/Cool)
- Fan mode (not yet implemented)
- Schedule control (not yet implemented)

## Entities

Once configured, you'll get a climate entity:

| Entity | Type | Description |
|--------|------|-------------|
| `climate.thermostat` | Climate | Main thermostat entity |

## Example Automations

### Temperature Alert
```yaml
automation:
  - alias: "Thermostat Temperature Alert"
    trigger:
      - platform: numeric_state
        entity_id: climate.thermostat
        attribute: current_temperature
        above: 80
    action:
      - service: notify.mobile_app
        data:
          message: "House temperature is above 80°F!"
```

### Log Temperature to InfluxDB
The climate entity automatically provides:
- `current_temperature` attribute
- `current_humidity` attribute (if available)

## Troubleshooting

### Entity shows "Unavailable"

1. Check if the API daemon is running:
   ```bash
   curl http://<thermostat-ip>:8080/health
   ```

2. Verify network connectivity between HA and thermostat

3. Check Home Assistant logs:
   ```
   Settings → System → Logs
   ```

### Thermostat IP Changed

The thermostat may get a new IP via DHCP. Options:
1. Set a static IP on the thermostat (via router DHCP reservation)
2. Update `configuration.yaml` with the new IP

## API Reference

The integration communicates with these endpoints:

| Endpoint | Method | Description |
|----------|--------|-------------|
| `/api/state` | GET | Returns current thermostat state |
| `/api/control` | POST | Set temperature (mode + temperature) |
| `/health` | GET | Health check |

### Control API

Both `mode` and `temperature` are required for reliable operation.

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

Mode values: 1=heat, 2=cool
Temperature range: 60-86°F

### Example API Response

```json
{
  "current_temp": 66.3,
  "humidity": 37.9,
  "mode": "heat",
  "mode_id": 1,
  "setpoint": 64,
  "heat_limit": 70,
  "cool_limit": 80,
  "fan_mode": 1,
  "compressor_running": false,
  "wifi_connected": true,
  "wifi_rssi": 34,
  "last_update": "2024-01-15 10:59:52.093"
}
```

## Safety Note

The API daemon can read thermostat state and control temperature settings. Temperature control uses the same IPC message format as the NetHome Plus app (cloud path), which is well-tested and reliable.

You can safely stop the daemon at any time without affecting the thermostat's normal operation - the thermostat will continue running with its last settings.

## License

Public Domain (Unlicense) - See [LICENSE](../LICENSE)
