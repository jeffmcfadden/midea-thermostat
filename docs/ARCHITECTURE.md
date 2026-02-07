# System Architecture

## Overview

Midea-based thermostats run **Tina Linux** (an OpenWrt-based distribution) on an Allwinner R528 SoC (ARMv7 Cortex-A7). The system uses multiple cooperating daemons that communicate via System V Message Queues.

## Hardware

### SoC
- **Allwinner R528** - Dual-core ARM Cortex-A7
- Linux kernel with System V IPC support
- UART for 24V HVAC terminal communication

### Connectivity
- WiFi for cloud/app connectivity
- ADB server on port 5555 (no authentication required on most devices)

## Software Components

```
┌─────────────────────────────────────────────────────────────────────┐
│                         User Interface                               │
├─────────────────────────────────────────────────────────────────────┤
│  ┌─────────────┐     ┌─────────────┐     ┌─────────────┐           │
│  │   meiju     │     │  NetHome+   │     │  Our API    │           │
│  │  (Touch UI) │     │  (Mobile)   │     │  (Local)    │           │
│  └──────┬──────┘     └──────┬──────┘     └──────┬──────┘           │
│         │                   │                   │                   │
├─────────┼───────────────────┼───────────────────┼───────────────────┤
│         │              Cloud│                   │Local              │
│         │                   ▼                   │                   │
│         │            ┌─────────────┐            │                   │
│         │            │   msmart    │◀───────────┘                   │
│         │            │   (Cloud)   │    IPC (msmart format)         │
│         │            └──────┬──────┘                                │
│         │                   │                                       │
│         ▼                   ▼                                       │
│  ┌─────────────────────────────────────────────────────────────┐   │
│  │                    System V Message Queues                   │   │
│  │  /tmp/ui_msg  /tmp/dev_msg  /tmp/msmart_msg  /tmp/deamon_msg│   │
│  └─────────────────────────────────────────────────────────────┘   │
│                             │                                       │
│                             ▼                                       │
│                      ┌─────────────┐                                │
│                      │   dev_app   │                                │
│                      │  (Control)  │                                │
│                      └──────┬──────┘                                │
│                             │ UART                                  │
├─────────────────────────────┼───────────────────────────────────────┤
│                             ▼                                       │
│                      ┌─────────────┐                                │
│                      │  24V HVAC   │                                │
│                      │  Terminal   │                                │
│                      └─────────────┘                                │
└─────────────────────────────────────────────────────────────────────┘
```

## Daemon Descriptions

### meiju (UI Application)
- **Size**: ~18MB (includes UI assets)
- **Purpose**: Touch screen interface
- **Responsibilities**:
  - Display current temperature, humidity, mode
  - Handle user touch input
  - Send control commands via IPC
  - Persist settings to flash

**Key Functions**:
| Function | Purpose |
|----------|---------|
| `dev_ctrl_temperature` | Handle temperature changes |
| `thermostat_dev_struct_save` | Persist settings |
| `thermostat_dev_set_single_mode_temp_request` | Set heat/cool temp |

### dev_app (Device Control)
- **Size**: ~679KB
- **Purpose**: Hardware control interface
- **Responsibilities**:
  - Process IPC messages from other daemons
  - Translate commands to UART protocol
  - Communicate with 24V HVAC terminal
  - Report sensor readings

**Key Functions**:
| Function | Purpose |
|----------|---------|
| `rac_dev_encorder_task` | Main message handler |
| `set24VTemp` | Set temperature on 24V terminal |
| `set24VMode` | Set mode on 24V terminal |
| `rac_uart_sender_task` | UART communication |

### msmart (Cloud Protocol)
- **Size**: ~1.3MB
- **Purpose**: Cloud connectivity
- **Responsibilities**:
  - Maintain connection to Midea cloud
  - Receive commands from mobile app
  - Translate cloud protocol to local IPC
  - Report state to cloud

### deamon (Watchdog)
- **Purpose**: System supervision
- **Responsibilities**:
  - Monitor other daemons
  - Restart crashed processes
  - System health checks

### librac_ipc.so (IPC Library)
- **Size**: ~68KB
- **Purpose**: Shared IPC abstraction
- **Responsibilities**:
  - Create/manage message queues
  - Send/receive messages between daemons

**Key Functions**:
| Function | Purpose |
|----------|---------|
| `rac_queue_create(id)` | Create or get existing queue |
| `rac_queue_send(dst_id, msg, len)` | Send message to queue |
| `rac_queue_recv(msg, timeout)` | Receive message from queue |

## Data Flow

### User Changes Temperature (Touch Screen)

```
User Touch → meiju → IPC (Event 36) → dev_app → UART → 24V Terminal
                 ↓
            Save to Flash
                 ↓
            msmart → Cloud → Mobile App Update
```

### Mobile App Changes Temperature (Cloud)

```
Mobile App → Cloud → msmart → IPC (Event 0x30000) → dev_app → UART → 24V Terminal
                                                        ↓
                                                   meiju (UI Update)
```

### Our Local API Changes Temperature

```
HTTP Request → thermostat_api → IPC (Event 0x30000) → dev_app → UART → 24V Terminal
                                                          ↓
                                                     meiju (UI Update)
```

By using the same IPC message format as the cloud (msmart), our local API integrates seamlessly with the existing system.

## File System Layout

```
/
├── tmp/
│   ├── .lastlog           # Current log file
│   ├── .lastlog.old       # Rotated log file
│   ├── ui_msg             # UI message queue file
│   ├── dev_msg            # Device message queue file
│   ├── msmart_msg         # Cloud message queue file
│   ├── deamon_msg         # Daemon message queue file
│   └── hal_msg            # HAL message queue file
├── usr/
│   ├── bin/
│   │   ├── meiju          # UI application
│   │   ├── dev_app        # Device control
│   │   ├── msmart         # Cloud protocol
│   │   └── deamon         # Watchdog
│   └── lib/
│       └── librac_ipc.so  # IPC library
└── etc/
    └── init.d/            # Startup scripts
```

## Logging

All daemons log to `/tmp/.lastlog`. The log rotates to `.lastlog.old` periodically.

### Log Format
```
[timestamp] [daemon] message
```

### Example Log Messages
```
# Temperature change
recv msmart frame  size=29
parse_tlv_24v_cmd] TempUnit:1,temperature:72
set24VTemp] rc24v_state mode=2 tempSet=72.000000
rc24v_state_save_flash!!!

# Mode change
recv msmart frame  size=47
MS_DEV_KEY_MODE tmpState=2
set24VMode] rc24v_state->last_mode=2,rc24v_state->current_mode=2
rc24v_state_save_flash!!!
```

## Security Considerations

### ADB Access
- Port 5555, no authentication
- Full shell access as root
- Intended for development/debugging

### Network
- Cloud connection to appsmb.com (Midea)
- No local authentication on HTTP API
- Consider firewall rules for local-only access

### Recommendations
1. Isolate thermostat on separate VLAN
2. Block internet access if cloud not needed
3. Firewall HTTP API to trusted hosts only

## Cross-Compilation

The device uses glibc 2.23. For best compatibility, use static musl builds:

```bash
# Using zig as cross-compiler
zig cc -target arm-linux-musleabihf -static -o binary binary.c
```

### Deployment
```bash
# Connect via ADB
adb connect <thermostat-ip>:5555

# Push binary
adb push binary /tmp/

# Make executable and run
adb shell "chmod +x /tmp/binary && /tmp/binary"
```

## Limitations

1. **MSG_COPY not supported** - Kernel doesn't support peeking messages without consuming
2. **Log rotation** - Logs rotate frequently; check `.lastlog.old` for recent history
3. **DHCP** - Thermostat may get new IP; consider DHCP reservation
4. **No official API** - All protocols reverse-engineered from observation
