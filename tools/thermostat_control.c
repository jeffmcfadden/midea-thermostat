/*
 * Thermostat Control Tool
 *
 * This tool controls the thermostat via IPC communication with dev_app.
 * It injects msmart-format frames into the dev_msg queue.
 *
 * DISCOVERY PROCESS:
 * The working message format was discovered by capturing traffic from the
 * NetHome Plus app. When the app changes temperature, the cloud sends frames
 * to msmart, which forwards them to dev_app via IPC. By replicating this
 * format, we can control the thermostat locally without cloud connectivity.
 *
 * MESSAGE FORMAT:
 * The IPC message consists of:
 *   - mtype: 1 (System V message type)
 *   - offset 0-3: reserved (0)
 *   - offset 4-7: event_type = 196608 (0x30000 = msmart frame event)
 *   - offset 8-11: frame_size = 29 (uint32, little-endian)
 *   - offset 12+: msmart frame (29 bytes)
 *
 * MSMART FRAME FORMAT (29 bytes):
 *   Byte 0:     0xAA (start marker)
 *   Byte 1:     0x1C (length = 28)
 *   Byte 2:     0x44 (device type)
 *   Bytes 3-7:  0x00 (reserved)
 *   Byte 8:     0x02 (command?)
 *   Byte 9:     0x02 (subcommand?)
 *   Bytes 10-16: [0xD0, 0x02, 0x41, 0x00, 0x00, 0x00, 0x01]
 *   Byte 17:    mode (1=heat, 2=cool)
 *   Bytes 18-22: [0x03, 0x00, 0x00, 0x00, 0x01]
 *   Byte 23:    temperature_encoded = temperature * 2 + 50
 *   Bytes 24-25: 0x00
 *   Bytes 26-28: checksum (can reuse original values)
 *
 * TEMPERATURE ENCODING:
 *   encoded = temperature * 2 + 50
 *   Examples:
 *     70°F = 70 * 2 + 50 = 190 (0xBE)
 *     72°F = 72 * 2 + 50 = 194 (0xC2)
 *     74°F = 74 * 2 + 50 = 198 (0xC6)
 *
 * Cross-compile: zig cc -target arm-linux-musleabihf -static -o thermostat_control thermostat_control.c
 *
 * Usage:
 *   ./thermostat_control test              # Test IPC connection (safe, read-only)
 *   ./thermostat_control status            # Show queue status
 *   ./thermostat_control set-temp MODE TEMP [--dry-run]  # Set temperature
 *
 * Examples:
 *   ./thermostat_control set-temp 2 72             # Set cooling to 72°F
 *   ./thermostat_control set-temp 1 70             # Set heating to 70°F
 *   ./thermostat_control set-temp 2 72 --dry-run   # Preview without sending
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <unistd.h>
#include <errno.h>
#include <sys/types.h>
#include <sys/ipc.h>
#include <sys/msg.h>

/* Queue paths */
#define DEV_MSG_PATH "/tmp/dev_msg"
#define FTOK_PROJ_ID 1

/* IPC event type for msmart frames */
#define EVENT_MSMART_FRAME  196608  /* 0x30000 */

/* msmart frame sizes */
#define MSMART_FRAME_SIZE       29  /* Temperature frame */
#define MSMART_MODE_FRAME_SIZE  47  /* Mode change frame */

/* Message buffer size (matches device) */
#define MSG_BUF_SIZE 1056

/* Temperature limits (Fahrenheit) */
#define MIN_TEMP 60
#define MAX_TEMP 86

/* Mode values */
#define MODE_HEAT 1
#define MODE_COOL 2

/* System V message structure */
struct sysv_msg {
    long mtype;
    char mtext[MSG_BUF_SIZE];
};

/* Get message queue ID */
int get_queue_id(const char *path) {
    key_t key = ftok(path, FTOK_PROJ_ID);
    if (key == -1) {
        fprintf(stderr, "ftok failed for %s: %s\n", path, strerror(errno));
        return -1;
    }

    int msqid = msgget(key, 0666);
    if (msqid == -1) {
        fprintf(stderr, "msgget failed for %s: %s\n", path, strerror(errno));
        return -1;
    }

    return msqid;
}

/* Print hex dump for debugging */
void hex_dump(const char *label, const void *data, size_t len) {
    const unsigned char *p = (const unsigned char *)data;
    printf("%s (%zu bytes):\n", label, len);
    for (size_t i = 0; i < len; i++) {
        if (i % 16 == 0) printf("  %04zx: ", i);
        printf("%02x ", p[i]);
        if (i % 16 == 15) printf("\n");
    }
    if (len % 16 != 0) printf("\n");
}

/* Show queue status */
int cmd_status(void) {
    printf("=== Message Queue Status ===\n\n");

    const char *paths[] = {
        "/tmp/ui_msg",
        "/tmp/dev_msg",
        "/tmp/msmart_msg",
        "/tmp/deamon_msg",
        "/tmp/hal_msg",
        NULL
    };

    for (int i = 0; paths[i] != NULL; i++) {
        key_t key = ftok(paths[i], FTOK_PROJ_ID);
        if (key == -1) continue;

        int msqid = msgget(key, 0666);
        if (msqid == -1) continue;

        struct msqid_ds buf;
        if (msgctl(msqid, IPC_STAT, &buf) == 0) {
            printf("[%s]\n", paths[i]);
            printf("  Queue ID: %d\n", msqid);
            printf("  Messages: %lu\n", buf.msg_qnum);
            printf("  Last sender PID: %d\n", buf.msg_lspid);
            printf("  Last receiver PID: %d\n", buf.msg_lrpid);
            printf("\n");
        }
    }

    return 0;
}

/* Test IPC connection (safe, read-only) */
int cmd_test(void) {
    printf("=== IPC Connection Test ===\n\n");

    int dev_queue = get_queue_id(DEV_MSG_PATH);
    if (dev_queue < 0) {
        printf("FAILED: Cannot access dev_msg queue\n");
        return 1;
    }
    printf("OK: dev_msg queue accessible (id=%d)\n", dev_queue);

    struct msqid_ds dev_stats;
    if (msgctl(dev_queue, IPC_STAT, &dev_stats) == 0) {
        printf("OK: dev_msg stats - %lu pending messages\n", dev_stats.msg_qnum);
    }

    printf("\nIPC test PASSED - queue is accessible.\n");
    printf("Note: This test only verified queue access, no commands sent.\n");

    return 0;
}

/*
 * Build msmart frame for temperature control
 *
 * This is the frame format used by the NetHome Plus app when
 * setting temperature via the cloud path.
 *
 * Note: Byte 17 must always be 0x02 (command type). It is NOT the HVAC mode.
 * This command only sets the temperature setpoint - it does not change
 * the HVAC mode (heat/cool). Mode must be changed via the thermostat UI.
 */
void build_msmart_frame(unsigned char *frame, int temperature) {
    /*
     * Base frame captured from app setting temp to 74°F:
     * aa 1c 44 00 00 00 00 00 02 02 d0 02 41 00 00 00 01 02 03 00 00 00 01 c6 00 00 c9 5d 96
     *
     * Key fields:
     *   [17] = 0x02 (command type, must be 0x02)
     *   [23] = temperature * 2 + 50
     */
    unsigned char base_frame[MSMART_FRAME_SIZE] = {
        0xaa, 0x1c, 0x44, 0x00, 0x00, 0x00, 0x00, 0x00,  /* header */
        0x02, 0x02, 0xd0, 0x02, 0x41, 0x00, 0x00, 0x00,  /* command info */
        0x01, 0x02, 0x03, 0x00, 0x00, 0x00, 0x01, 0xc6,  /* [17]=0x02, [23]=temp */
        0x00, 0x00, 0xc9, 0x5d, 0x96                     /* padding + checksum */
    };

    memcpy(frame, base_frame, MSMART_FRAME_SIZE);

    /* Encode temperature at byte 23: encoded = temp * 2 + 50 */
    frame[23] = (unsigned char)(temperature * 2 + 50);

    /* Note: We're reusing the original checksum bytes (26-28).
     * This works because dev_app's TLV parser extracts fields
     * without strictly validating the frame checksum.
     */
}

/*
 * Build msmart frame for mode change
 *
 * Mode change uses a different 47-byte frame format discovered by
 * capturing NetHome Plus app traffic.
 *
 * API mode values vs frame encoding:
 *   mode=1 (Heat) → frame byte 35 = 0x04 (tmpState=4)
 *   mode=2 (Cool) → frame byte 35 = 0x02 (tmpState=2)
 *
 * The tmpState values in the frame are different from the mode_id
 * reported by the API, but they map to the same actual modes.
 */
void build_mode_frame(unsigned char *frame, int mode) {
    /*
     * Base frame captured from app switching to cool mode:
     * aa 2e 44 00 00 00 00 00 02 02 d0 05 41 00 00 00
     * 01 02 67 00 00 00 01 02 01 00 00 00 01 03 02 00
     * 00 00 01 02 1f 00 00 00 01 0a 00 00 d9 42 b8
     *
     * Key fields:
     *   [35] = mode indicator (0x02=cool, 0x04=heat)
     *   [41] = secondary indicator (0x0a=cool, 0x0b=heat)
     */
    unsigned char base_frame[MSMART_MODE_FRAME_SIZE] = {
        0xaa, 0x2e, 0x44, 0x00, 0x00, 0x00, 0x00, 0x00,  /* header */
        0x02, 0x02, 0xd0, 0x05, 0x41, 0x00, 0x00, 0x00,  /* command info */
        0x01, 0x02, 0x67, 0x00, 0x00, 0x00, 0x01, 0x02,  /* TLV data */
        0x01, 0x00, 0x00, 0x00, 0x01, 0x03, 0x02, 0x00,
        0x00, 0x00, 0x01, 0x02, 0x1f, 0x00, 0x00, 0x00,  /* [35]=mode */
        0x01, 0x0a, 0x00, 0x00, 0xd9, 0x42, 0xb8         /* [41]=secondary */
    };

    memcpy(frame, base_frame, MSMART_MODE_FRAME_SIZE);

    /* Set mode-specific bytes */
    if (mode == MODE_HEAT) {
        frame[35] = 0x04;  /* tmpState=4 for heat */
        frame[41] = 0x0b;
    } else if (mode == MODE_COOL) {
        frame[35] = 0x02;  /* tmpState=2 for cool */
        frame[41] = 0x0a;
    }
    /* Note: Reusing checksum bytes (44-46) */
}

/*
 * Set thermostat temperature
 *
 * This sends an msmart-format frame to dev_app via the dev_msg queue.
 * The frame format was discovered by capturing NetHome Plus app traffic.
 *
 * Note: This only sets the temperature setpoint. It does NOT change the
 * HVAC mode (heat/cool). Mode must be changed via the thermostat UI.
 */
int cmd_set_temp(int temperature, int dry_run) {
    printf("=== Set Temperature ===\n\n");

    /* Validate temperature */
    if (temperature < MIN_TEMP || temperature > MAX_TEMP) {
        fprintf(stderr, "Error: Temperature must be between %d and %d°F\n",
                MIN_TEMP, MAX_TEMP);
        return 1;
    }

    printf("Temperature: %d°F\n", temperature);
    printf("Encoded temperature: 0x%02X (%d)\n\n",
           temperature * 2 + 50, temperature * 2 + 50);

    /* Build the msmart frame */
    unsigned char frame[MSMART_FRAME_SIZE];
    build_msmart_frame(frame, temperature);

    /* Build the IPC message */
    struct sysv_msg msg;
    memset(&msg, 0, sizeof(msg));
    msg.mtype = 1;

    /* Set event type at offset 4 */
    *(uint32_t *)&msg.mtext[4] = EVENT_MSMART_FRAME;

    /* Set frame size at offset 8 */
    *(uint32_t *)&msg.mtext[8] = MSMART_FRAME_SIZE;

    /* Copy frame data at offset 12 */
    memcpy(&msg.mtext[12], frame, MSMART_FRAME_SIZE);

    /* Show what we're sending */
    printf("IPC Message Structure:\n");
    printf("  mtype: %ld\n", msg.mtype);
    printf("  event_type: %u (0x%X)\n", EVENT_MSMART_FRAME, EVENT_MSMART_FRAME);
    printf("  frame_size: %d\n", MSMART_FRAME_SIZE);
    printf("\n");
    hex_dump("msmart frame", frame, MSMART_FRAME_SIZE);
    printf("\n");

    if (dry_run) {
        printf("DRY RUN - message NOT sent.\n");
        printf("Remove --dry-run flag to send the message.\n");
        return 0;
    }

    /* Get queue */
    int queue = get_queue_id(DEV_MSG_PATH);
    if (queue < 0) {
        return 1;
    }

    /* Send the message */
    printf("Sending to %s...\n", DEV_MSG_PATH);
    int ret = msgsnd(queue, &msg, MSG_BUF_SIZE, IPC_NOWAIT);
    if (ret == -1) {
        fprintf(stderr, "msgsnd failed: %s\n", strerror(errno));
        return 1;
    }

    printf("Message sent successfully.\n\n");
    printf("Verification:\n");
    printf("  1. Check thermostat display for new setpoint\n");
    printf("  2. Check logs: tail -f /tmp/.lastlog | grep set24VTemp\n");
    printf("     Expected: set24VTemp] ... tempSet=%d.000000\n", temperature);

    return 0;
}

/*
 * Set thermostat mode (heat/cool)
 *
 * This sends a 47-byte msmart mode frame to dev_app via the dev_msg queue.
 * The frame format was discovered by capturing NetHome Plus app traffic.
 */
int cmd_set_mode(int mode, int dry_run) {
    printf("=== Set Mode ===\n\n");

    /* Validate mode */
    if (mode != MODE_HEAT && mode != MODE_COOL) {
        fprintf(stderr, "Error: Mode must be %d (heat) or %d (cool)\n",
                MODE_HEAT, MODE_COOL);
        return 1;
    }

    const char *mode_name = (mode == MODE_HEAT) ? "heat" : "cool";
    printf("Mode: %d (%s)\n\n", mode, mode_name);

    /* Build the mode frame */
    unsigned char frame[MSMART_MODE_FRAME_SIZE];
    build_mode_frame(frame, mode);

    /* Build the IPC message */
    struct sysv_msg msg;
    memset(&msg, 0, sizeof(msg));
    msg.mtype = 1;

    /* Set event type at offset 4 */
    *(uint32_t *)&msg.mtext[4] = EVENT_MSMART_FRAME;

    /* Set frame size at offset 8 */
    *(uint32_t *)&msg.mtext[8] = MSMART_MODE_FRAME_SIZE;

    /* Copy frame data at offset 12 */
    memcpy(&msg.mtext[12], frame, MSMART_MODE_FRAME_SIZE);

    /* Show what we're sending */
    printf("IPC Message Structure:\n");
    printf("  mtype: %ld\n", msg.mtype);
    printf("  event_type: %u (0x%X)\n", EVENT_MSMART_FRAME, EVENT_MSMART_FRAME);
    printf("  frame_size: %d\n", MSMART_MODE_FRAME_SIZE);
    printf("\n");
    hex_dump("msmart mode frame", frame, MSMART_MODE_FRAME_SIZE);
    printf("\n");

    if (dry_run) {
        printf("DRY RUN - message NOT sent.\n");
        printf("Remove --dry-run flag to send the message.\n");
        return 0;
    }

    /* Get queue */
    int queue = get_queue_id(DEV_MSG_PATH);
    if (queue < 0) {
        return 1;
    }

    /* Send the message */
    printf("Sending to %s...\n", DEV_MSG_PATH);
    int ret = msgsnd(queue, &msg, MSG_BUF_SIZE, IPC_NOWAIT);
    if (ret == -1) {
        fprintf(stderr, "msgsnd failed: %s\n", strerror(errno));
        return 1;
    }

    printf("Message sent successfully.\n\n");
    printf("Verification:\n");
    printf("  1. Check thermostat display for mode change\n");
    printf("  2. Check logs: tail -f /tmp/.lastlog | grep tmpState\n");
    printf("     Expected: tmpState=%d\n", (mode == MODE_HEAT) ? 4 : 2);

    return 0;
}

void print_usage(const char *prog) {
    printf("Thermostat Control Tool\n");
    printf("Controls Midea-based thermostat via local IPC\n\n");
    printf("Usage: %s <command> [args]\n\n", prog);
    printf("Commands:\n");
    printf("  status              Show message queue status\n");
    printf("  test                Test IPC connection (safe, read-only)\n");
    printf("  set-temp TEMP [--dry-run]\n");
    printf("                      Set thermostat temperature setpoint\n");
    printf("                      TEMP: %d-%d (Fahrenheit)\n", MIN_TEMP, MAX_TEMP);
    printf("  set-mode MODE [--dry-run]\n");
    printf("                      Set HVAC mode\n");
    printf("                      MODE: 1=heat, 2=cool\n");
    printf("\n");
    printf("Examples:\n");
    printf("  %s status                # Show queue info\n", prog);
    printf("  %s test                  # Test IPC access\n", prog);
    printf("  %s set-temp 72           # Set setpoint to 72°F\n", prog);
    printf("  %s set-temp 72 --dry-run # Preview message\n", prog);
    printf("  %s set-mode 2            # Set to cooling mode\n", prog);
    printf("  %s set-mode 1            # Set to heating mode\n", prog);
    printf("\n");
    printf("Notes:\n");
    printf("  - Uses msmart frame format (same as NetHome Plus app)\n");
    printf("  - Temperature frames are 29 bytes, mode frames are 47 bytes\n");
}

int main(int argc, char *argv[]) {
    if (argc < 2) {
        print_usage(argv[0]);
        return 1;
    }

    if (strcmp(argv[1], "status") == 0) {
        return cmd_status();
    }
    else if (strcmp(argv[1], "test") == 0) {
        return cmd_test();
    }
    else if (strcmp(argv[1], "set-temp") == 0) {
        if (argc < 3) {
            fprintf(stderr, "Usage: %s set-temp TEMP [--dry-run]\n", argv[0]);
            fprintf(stderr, "  TEMP: %d-%d (Fahrenheit)\n", MIN_TEMP, MAX_TEMP);
            return 1;
        }
        int temp = atoi(argv[2]);
        int dry_run = (argc > 3 && strcmp(argv[3], "--dry-run") == 0);

        return cmd_set_temp(temp, dry_run);
    }
    else if (strcmp(argv[1], "set-mode") == 0) {
        if (argc < 3) {
            fprintf(stderr, "Usage: %s set-mode MODE [--dry-run]\n", argv[0]);
            fprintf(stderr, "  MODE: 1=heat, 2=cool\n");
            return 1;
        }
        int mode = atoi(argv[2]);
        int dry_run = (argc > 3 && strcmp(argv[3], "--dry-run") == 0);

        return cmd_set_mode(mode, dry_run);
    }
    else if (strcmp(argv[1], "--help") == 0 || strcmp(argv[1], "-h") == 0) {
        print_usage(argv[0]);
        return 0;
    }
    else {
        fprintf(stderr, "Unknown command: %s\n", argv[1]);
        print_usage(argv[0]);
        return 1;
    }

    return 0;
}
