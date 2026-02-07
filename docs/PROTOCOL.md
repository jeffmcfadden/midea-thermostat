# IPC Protocol Documentation

## Overview

Midea-based thermostats use **System V Message Queues** for inter-process communication between the various daemons running on the device.

## Message Queue System

### Queue Names and Paths

| Queue File | Purpose | Primary Users |
|------------|---------|---------------|
| /tmp/ui_msg | UI messages | meiju → others |
| /tmp/dev_msg | Device control | dev_app ↔ others |
| /tmp/msmart_msg | Cloud protocol | msmart ↔ others |
| /tmp/deamon_msg | Daemon control | deamon |
| /tmp/hal_msg | HAL layer | dev_app |

### Queue IDs

```c
RAC_ID_UI        = 0  // meiju (UI)
RAC_ID_MSMART    = 1  // msmart (cloud)
RAC_ID_MSPEECH   = 2  // speech (unused)
RAC_ID_DEV       = 3  // dev_app (device control)
RAC_ID_DEAMON    = 4  // deamon (watchdog)
RAC_ID_TEST      = 5  // test
RAC_ID_HAL       = 6  // hal
```

### ftok Parameters

```c
key_t key = ftok("/tmp/dev_msg", 1);  // proj_id = 1
```

## Message Structure

### System V Message Wrapper

```c
struct sysv_msgbuf {
    long mtype;           // Always 1
    char mtext[1056];     // Message payload
};
```

### RAC Message Frame

```c
struct rac_msg_frame {
    uint32_t reserved;       // offset 0:  Always 0
    uint32_t event_type;     // offset 4:  Event ID
    uint32_t frame_size;     // offset 8:  Size of payload (for msmart frames)
    char     payload[];      // offset 12: Event-specific payload
};
```

## Event Types

| Event | Hex | Description |
|-------|-----|-------------|
| 14 | 0x0E | Sensor query command |
| 15 | 0x0F | Sensor data response |
| 35 | 0x23 | UI state request |
| 36 | 0x24 | Async command (UI → dev_app) |
| 37 | 0x25 | UI device state response |
| 38 | 0x26 | Async command acknowledgment |
| 196608 | 0x30000 | msmart frame received |

## Temperature Control Protocol

### Working Format (Confirmed)

Temperature control uses **Event 196608 (0x30000)** with an msmart-format frame.

```c
struct temperature_control_msg {
    long mtype;                    // Always 1
    uint32_t reserved;             // offset 0:  0
    uint32_t event_type;           // offset 4:  196608 (0x30000)
    uint32_t frame_size;           // offset 8:  29
    uint8_t  frame[29];            // offset 12: msmart frame
};
```

### msmart Frame Format (29 bytes)

```
Offset  Value    Description
------  -------  -----------
0       0xAA     Start marker
1       0x1C     Length (28)
2       0x44     Device type (thermostat)
3-7     0x00     Reserved
8       0x02     Command type
9       0x02     Subcommand
10-16   TLV      TLV-encoded data
17      0x02     Fixed (must be 0x02)
18-22   TLV      More TLV data
23      TEMP     Temperature encoded
24-25   0x00     Padding
26-28   CHKSUM   Checksum (reusable)
```

### Temperature Encoding

```
encoded_byte = temperature_fahrenheit * 2 + 50

Examples:
  68°F → 68 * 2 + 50 = 186 (0xBA)
  70°F → 70 * 2 + 50 = 190 (0xBE)
  72°F → 72 * 2 + 50 = 194 (0xC2)
  74°F → 74 * 2 + 50 = 198 (0xC6)
```

### Example Temperature Frame

Setting temperature to 72°F:

```
aa 1c 44 00 00 00 00 00 02 02 d0 02 41 00 00 00
01 02 03 00 00 00 01 c2 00 00 c9 5d 96
                     ^^ temperature encoded (72*2+50=194=0xC2)
```

## Mode Control Protocol

### Mode Frame Format (47 bytes)

Mode changes use a different frame format:

```c
struct mode_control_msg {
    long mtype;                    // Always 1
    uint32_t reserved;             // offset 0:  0
    uint32_t event_type;           // offset 4:  196608 (0x30000)
    uint32_t frame_size;           // offset 8:  47
    uint8_t  frame[47];            // offset 12: msmart mode frame
};
```

### Mode Frame Structure

```
Offset  Value    Description
------  -------  -----------
0       0xAA     Start marker
1       0x2E     Length (46)
2       0x44     Device type
3-7     0x00     Reserved
8-34    TLV      TLV-encoded data
35      MODE     Mode indicator (0x02=cool, 0x04=heat)
36-40   TLV      More TLV data
41      SEC      Secondary indicator (0x0a=cool, 0x0b=heat)
42-46   CHKSUM   Checksum
```

### Mode Values

| API Mode | Frame Byte 35 | Frame Byte 41 | Description |
|----------|---------------|---------------|-------------|
| 1 | 0x04 | 0x0b | Heat |
| 2 | 0x02 | 0x0a | Cool |

### Example Mode Frames

**Cool mode:**
```
aa 2e 44 00 00 00 00 00 02 02 d0 05 41 00 00 00
01 02 67 00 00 00 01 02 01 00 00 00 01 03 02 00
00 00 01 02 1f 00 00 00 01 0a 00 00 d9 42 b8
          ^^ byte 35 = 0x02 (cool)     ^^ byte 41 = 0x0a
```

**Heat mode:**
```
aa 2e 44 00 00 00 00 00 02 02 d0 05 41 00 00 00
01 02 67 00 00 00 01 02 01 00 00 00 01 03 02 00
00 00 01 04 1f 00 00 00 01 0b 00 00 a3 22 0b
          ^^ byte 35 = 0x04 (heat)     ^^ byte 41 = 0x0b
```

## Reliable Control Pattern

For reliable operation, always send **both mode and temperature** together:

1. Send temperature frame first (29 bytes)
2. Wait ~500ms
3. Send mode frame (47 bytes)

This ensures both the internal state and physical display update correctly.

## UART Protocol (24V Terminal)

### Frame Format

Communication with the 24V HVAC terminal uses UART (typically /dev/ttyS2):

```
Request:  aa a3 00 00 00 00 a5 5e 0f [data] [checksum] 55
          ^  ^                 ^  ^                    ^
          │  │                 │  │                    End byte
          │  │                 │  Length
          │  │                 Header
          │  Command type
          Start byte

Response: aa a3 00 00 00 00 a5 5e 18 [data] [checksum] 55
```

### Terminal State Variables

From UART responses:

```
cpTempUnit: 1 (Fahrenheit) or 0 (Celsius)
Tt: Current temperature
Thigh: Cooling limit
Tlow: Heating limit
Ts: Current setpoint
op_mode: Operating mode (bitmask)
terminal_state: Relay states

24V Terminal I/O:
- O/B: Reversing valve (heat pump)
- G: Fan relay
- W1/W2: Heat stages
- Y1/Y2: Cool stages
- RC/RH: Transformer commons
```

## Log Messages

### Successful Temperature Change

```
recv msmart frame  size=29
parse_tlv_24v_cmd] TempUnit:1,temperature:72
set24VTemp] rc24v_state mode=2 tempSet=72.000000
rc24v_state_save_flash!!!
```

### Successful Mode Change

```
recv msmart frame  size=47
MS_DEV_KEY_MODE tmpState=2
set24VMode] rc24v_state->last_mode=2,rc24v_state->current_mode=2
rc24v_state_save_flash!!!
```

## Key Functions

### meiju (UI) Functions

| Function | Purpose |
|----------|---------|
| `dev_ctrl_temperature` | Temperature control handler |
| `thermostat_dev_struct_save` | Persist settings |
| `thermostat_dev_set_single_mode_temp_request` | Heat/cool temp |
| `thermostat_dev_set_dual_mode_temp_request` | Auto mode temps |

### dev_app (Control) Functions

| Function | Purpose |
|----------|---------|
| `rac_dev_encorder_task` | Main message handler |
| `set24VTemp` | Set temperature on 24V terminal |
| `set24VMode` | Set mode on 24V terminal |
| `rac_uart_sender_task` | UART communication |

### librac_ipc.so Functions

| Function | Purpose |
|----------|---------|
| `rac_queue_create(id)` | Create/get queue |
| `rac_queue_send(dst_id, msg, len)` | Send message |
| `rac_queue_recv(msg, timeout)` | Receive message |

## Implementation Notes

1. **Queue path**: Send to `/tmp/dev_msg`, not ui_msg or msmart_msg
2. **mtype**: Always set to 1
3. **Event type**: Use 196608 (0x30000) for control commands
4. **Checksums**: Original captured values work; strict validation not enforced
5. **Order**: Send temperature first, then mode for reliable display updates
