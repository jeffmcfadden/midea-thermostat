/*
 * Thermostat HTTP API Daemon
 *
 * A standalone HTTP server that exposes thermostat state and control via REST API.
 * Reads state from log files and controls temperature via IPC messages.
 *
 * Endpoints:
 *   GET  /api/state     - Returns current thermostat state as JSON
 *   POST /api/control   - Set temperature (JSON body: {"mode": 2, "temperature": 72})
 *   GET  /health        - Health check endpoint
 *
 * Usage:
 *   ./thermostat_api              # Run on default port 8080
 *   ./thermostat_api -p 8888      # Run on custom port
 *   ./thermostat_api -d           # Daemonize (run in background)
 *
 * Cross-compile:
 *   zig cc -target arm-linux-musleabihf -static -o thermostat_api thermostat_api.c
 *
 * SAFETY: State reading is independent and read-only. Temperature control
 * uses the same IPC format as the NetHome Plus app.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <unistd.h>
#include <signal.h>
#include <errno.h>
#include <time.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/ipc.h>
#include <sys/msg.h>
#include <netinet/in.h>
#include <arpa/inet.h>

#define DEFAULT_PORT 8080
#define MAX_REQUEST 4096
#define MAX_RESPONSE 8192
#define MAX_LINE 2048
#define LOG_FILE "/tmp/.lastlog"
#define LOG_FILE_OLD "/tmp/.lastlog.old"

/* IPC constants for temperature control */
#define DEV_MSG_PATH "/tmp/dev_msg"
#define FTOK_PROJ_ID 1
#define EVENT_MSMART_FRAME 196608  /* 0x30000 */
#define MSMART_FRAME_SIZE 29
#define MSMART_MODE_FRAME_SIZE 47
#define MSG_BUF_SIZE 1056

/* Temperature limits */
#define MIN_TEMP 60
#define MAX_TEMP 86

/* Mode values */
#define MODE_HEAT 1
#define MODE_COOL 2

/* Global flag for graceful shutdown */
static volatile int running = 1;

/* System V message structure for IPC */
struct sysv_msg {
    long mtype;
    char mtext[MSG_BUF_SIZE];
};

/* Thermostat state structure */
struct thermostat_state {
    float current_temp;
    float humidity;
    float setpoint;      /* Active setpoint regardless of mode */
    float heat_limit;    /* Lower limit (Tlow, for auto mode) */
    float cool_limit;    /* Upper limit (Thigh, for auto mode) */
    int mode;
    int fan_mode;
    int compressor_state;
    int wifi_connected;
    int wifi_rssi;
    char last_update[32];
};

/* Signal handler for graceful shutdown */
void handle_signal(int sig) {
    if (sig == SIGINT || sig == SIGTERM) {
        running = 0;
    }
}

/* Parse log files for thermostat state (same logic as thermostat_state.c) */
void parse_log_file(const char *filename, struct thermostat_state *state) {
    FILE *f = fopen(filename, "r");
    if (!f) return;

    char line[MAX_LINE];
    while (fgets(line, sizeof(line), f)) {
        /* Extract timestamp */
        if (strlen(line) > 23) {
            strncpy(state->last_update, line, 23);
            state->last_update[23] = '\0';
        }

        /* Parse sensor data: sensor->f_temp = X  sensor->humi_val = Y */
        if (strstr(line, "sensor->f_temp")) {
            float temp;
            char *p = strstr(line, "f_temp");
            if (p && sscanf(p, "f_temp = %f", &temp) == 1) {
                state->current_temp = temp;
            }
            p = strstr(line, "humi_val");
            if (p) {
                float humi;
                if (sscanf(p, "humi_val = %f", &humi) == 1) {
                    state->humidity = humi;
                }
            }
        }

        /* Parse compensated temp: t_after_comp = X h_after_comp = Y */
        if (strstr(line, "t_after_comp")) {
            float temp;
            char *p = strstr(line, "t_after_comp");
            if (p && sscanf(p, "t_after_comp = %f", &temp) == 1) {
                state->current_temp = temp;
            }
            p = strstr(line, "h_after_comp");
            if (p) {
                float humi;
                if (sscanf(p, "h_after_comp = %f", &humi) == 1) {
                    state->humidity = humi;
                }
            }
        }

        /* Parse 24V state: Tt:X Thigh:X Tlow:X Ts:X */
        if (strstr(line, "Tt:") && strstr(line, "Thigh:")) {
            char *p;
            float val;
            p = strstr(line, "Thigh:");
            if (p && sscanf(p, "Thigh:%f", &val) == 1) {
                state->cool_limit = val;
            }
            p = strstr(line, "Tlow:");
            if (p && sscanf(p, "Tlow:%f", &val) == 1) {
                state->heat_limit = val;
            }
            p = strstr(line, "Ts:");
            if (p && sscanf(p, "Ts:%f", &val) == 1) {
                state->setpoint = val;
            }
        }

        /* Parse UI refresh: mode=X, fan_state=X, compressor_state=X */
        if (strstr(line, "page_ui_refresh_background")) {
            int val;
            char *p = strstr(line, "mode=");
            if (p && sscanf(p, "mode=%d", &val) == 1) {
                state->mode = val;
            }
            p = strstr(line, "fan_state=");
            if (p && sscanf(p, "fan_state=%d", &val) == 1) {
                state->fan_mode = val;
            }
            p = strstr(line, "compressor_state=");
            if (p && sscanf(p, "compressor_state=%d", &val) == 1) {
                state->compressor_state = val;
            }
            /* Note: Don't use coolTemperValue - use Ts from 24V state instead */
        }

        /* Parse wifi state */
        if (strstr(line, "wifi_connected:")) {
            int val;
            char *p = strstr(line, "wifi_connected:");
            if (p && sscanf(p, "wifi_connected:%d", &val) == 1) {
                state->wifi_connected = val;
            }
            p = strstr(line, "wifi_rssi:");
            if (p && sscanf(p, "wifi_rssi:%d", &val) == 1) {
                state->wifi_rssi = val;
            }
        }
    }

    fclose(f);
}

/* Get current thermostat state */
void get_state(struct thermostat_state *state) {
    memset(state, 0, sizeof(*state));
    parse_log_file(LOG_FILE_OLD, state);
    parse_log_file(LOG_FILE, state);
}

/* Get mode string */
const char *mode_string(int mode) {
    switch (mode) {
        case 0: return "off";
        case 1: return "heat";
        case 2: return "cool";
        case 3: return "auto";
        default: return "unknown";
    }
}

/* Build JSON response for state */
int build_state_json(char *buf, size_t bufsize) {
    struct thermostat_state state;
    get_state(&state);

    return snprintf(buf, bufsize,
        "{\n"
        "  \"current_temp\": %.1f,\n"
        "  \"humidity\": %.1f,\n"
        "  \"mode\": \"%s\",\n"
        "  \"mode_id\": %d,\n"
        "  \"setpoint\": %.0f,\n"
        "  \"heat_limit\": %.0f,\n"
        "  \"cool_limit\": %.0f,\n"
        "  \"fan_mode\": %d,\n"
        "  \"compressor_running\": %s,\n"
        "  \"wifi_connected\": %s,\n"
        "  \"wifi_rssi\": %d,\n"
        "  \"last_update\": \"%s\"\n"
        "}\n",
        state.current_temp,
        state.humidity,
        mode_string(state.mode),
        state.mode,
        state.setpoint,
        state.heat_limit,
        state.cool_limit,
        state.fan_mode,
        state.compressor_state ? "true" : "false",
        state.wifi_connected ? "true" : "false",
        state.wifi_rssi,
        state.last_update
    );
}

/*
 * Set thermostat temperature via IPC
 *
 * Uses msmart frame format (same as NetHome Plus app).
 * Note: This only sets the setpoint temperature. It does NOT change
 * the HVAC mode (heat/cool). Mode must be changed via the thermostat UI.
 *
 * Returns 0 on success, -1 on error.
 */
int set_temperature(int temperature, char *error_buf, size_t error_size) {
    /* Validate temperature */
    if (temperature < MIN_TEMP || temperature > MAX_TEMP) {
        snprintf(error_buf, error_size, "Temperature must be between %d and %d",
                 MIN_TEMP, MAX_TEMP);
        return -1;
    }

    /* Build msmart frame - byte 17 must be 0x02 (command type, not HVAC mode) */
    unsigned char frame[MSMART_FRAME_SIZE] = {
        0xaa, 0x1c, 0x44, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x02, 0x02, 0xd0, 0x02, 0x41, 0x00, 0x00, 0x00,
        0x01, 0x02, 0x03, 0x00, 0x00, 0x00, 0x01, 0xc6,
        0x00, 0x00, 0xc9, 0x5d, 0x96
    };

    /* Encode temperature at byte 23 */
    frame[23] = (unsigned char)(temperature * 2 + 50);

    /* Build IPC message */
    struct sysv_msg msg;
    memset(&msg, 0, sizeof(msg));
    msg.mtype = 1;

    /* Set event type at offset 4 */
    *(uint32_t *)&msg.mtext[4] = EVENT_MSMART_FRAME;

    /* Set frame size at offset 8 */
    *(uint32_t *)&msg.mtext[8] = MSMART_FRAME_SIZE;

    /* Copy frame data at offset 12 */
    memcpy(&msg.mtext[12], frame, MSMART_FRAME_SIZE);

    /* Get IPC queue */
    key_t key = ftok(DEV_MSG_PATH, FTOK_PROJ_ID);
    if (key == -1) {
        snprintf(error_buf, error_size, "ftok failed: %s", strerror(errno));
        return -1;
    }

    int msqid = msgget(key, 0666);
    if (msqid == -1) {
        snprintf(error_buf, error_size, "msgget failed: %s", strerror(errno));
        return -1;
    }

    /* Send the message */
    if (msgsnd(msqid, &msg, MSG_BUF_SIZE, IPC_NOWAIT) == -1) {
        snprintf(error_buf, error_size, "msgsnd failed: %s", strerror(errno));
        return -1;
    }

    return 0;
}

/*
 * Set thermostat mode (heat/cool) via IPC
 *
 * Uses msmart 47-byte mode frame format discovered from NetHome Plus app.
 * Mode values:
 *   1 = Heat (frame byte 35 = 0x04)
 *   2 = Cool (frame byte 35 = 0x02)
 *
 * Returns 0 on success, -1 on error.
 */
int set_mode(int mode, char *error_buf, size_t error_size) {
    /* Validate mode */
    if (mode != MODE_HEAT && mode != MODE_COOL) {
        snprintf(error_buf, error_size, "Mode must be %d (heat) or %d (cool)",
                 MODE_HEAT, MODE_COOL);
        return -1;
    }

    /* Build msmart mode frame */
    unsigned char frame[MSMART_MODE_FRAME_SIZE] = {
        0xaa, 0x2e, 0x44, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x02, 0x02, 0xd0, 0x05, 0x41, 0x00, 0x00, 0x00,
        0x01, 0x02, 0x67, 0x00, 0x00, 0x00, 0x01, 0x02,
        0x01, 0x00, 0x00, 0x00, 0x01, 0x03, 0x02, 0x00,
        0x00, 0x00, 0x01, 0x02, 0x1f, 0x00, 0x00, 0x00,
        0x01, 0x0a, 0x00, 0x00, 0xd9, 0x42, 0xb8
    };

    /* Set mode-specific bytes */
    if (mode == MODE_HEAT) {
        frame[35] = 0x04;  /* tmpState=4 for heat */
        frame[41] = 0x0b;
    } else if (mode == MODE_COOL) {
        frame[35] = 0x02;  /* tmpState=2 for cool */
        frame[41] = 0x0a;
    }

    /* Build IPC message */
    struct sysv_msg msg;
    memset(&msg, 0, sizeof(msg));
    msg.mtype = 1;

    /* Set event type at offset 4 */
    *(uint32_t *)&msg.mtext[4] = EVENT_MSMART_FRAME;

    /* Set frame size at offset 8 */
    *(uint32_t *)&msg.mtext[8] = MSMART_MODE_FRAME_SIZE;

    /* Copy frame data at offset 12 */
    memcpy(&msg.mtext[12], frame, MSMART_MODE_FRAME_SIZE);

    /* Get IPC queue */
    key_t key = ftok(DEV_MSG_PATH, FTOK_PROJ_ID);
    if (key == -1) {
        snprintf(error_buf, error_size, "ftok failed: %s", strerror(errno));
        return -1;
    }

    int msqid = msgget(key, 0666);
    if (msqid == -1) {
        snprintf(error_buf, error_size, "msgget failed: %s", strerror(errno));
        return -1;
    }

    /* Send the message */
    if (msgsnd(msqid, &msg, MSG_BUF_SIZE, IPC_NOWAIT) == -1) {
        snprintf(error_buf, error_size, "msgsnd failed: %s", strerror(errno));
        return -1;
    }

    return 0;
}

/* Simple JSON parser for control requests */
int parse_control_json(const char *json, int *mode, int *temperature) {
    *mode = 0;
    *temperature = 0;

    /* Look for "mode": N */
    const char *p = strstr(json, "\"mode\"");
    if (p) {
        p = strchr(p, ':');
        if (p) {
            *mode = atoi(p + 1);
        }
    }

    /* Look for "temperature": N */
    p = strstr(json, "\"temperature\"");
    if (p) {
        p = strchr(p, ':');
        if (p) {
            *temperature = atoi(p + 1);
        }
    }

    /* Both mode and temperature must be provided */
    return (*mode > 0 && *temperature > 0) ? 0 : -1;
}

/* Build HTTP response */
int build_http_response(char *buf, size_t bufsize, int status_code,
                        const char *status_text, const char *content_type,
                        const char *body) {
    return snprintf(buf, bufsize,
        "HTTP/1.1 %d %s\r\n"
        "Content-Type: %s\r\n"
        "Content-Length: %zu\r\n"
        "Access-Control-Allow-Origin: *\r\n"
        "Access-Control-Allow-Methods: GET, POST, OPTIONS\r\n"
        "Access-Control-Allow-Headers: Content-Type\r\n"
        "Connection: close\r\n"
        "\r\n"
        "%s",
        status_code, status_text, content_type, strlen(body), body);
}

/* Handle HTTP request */
void handle_request(int client_fd) {
    char request[MAX_REQUEST];
    char response[MAX_RESPONSE];
    char body[MAX_RESPONSE / 2];

    /* Read request */
    ssize_t n = recv(client_fd, request, sizeof(request) - 1, 0);
    if (n <= 0) {
        close(client_fd);
        return;
    }
    request[n] = '\0';

    /* Parse request line */
    char method[16], path[256];
    if (sscanf(request, "%15s %255s", method, path) != 2) {
        strcpy(body, "{\"error\": \"Bad request\"}");
        build_http_response(response, sizeof(response), 400, "Bad Request",
                           "application/json", body);
        send(client_fd, response, strlen(response), 0);
        close(client_fd);
        return;
    }

    /* Handle OPTIONS (CORS preflight) */
    if (strcmp(method, "OPTIONS") == 0) {
        strcpy(body, "");
        build_http_response(response, sizeof(response), 204, "No Content",
                           "text/plain", body);
        send(client_fd, response, strlen(response), 0);
        close(client_fd);
        return;
    }

    /* Route GET requests */
    if (strcmp(method, "GET") == 0) {
        if (strcmp(path, "/api/state") == 0 || strcmp(path, "/api/state/") == 0) {
            /* Return thermostat state */
            build_state_json(body, sizeof(body));
            build_http_response(response, sizeof(response), 200, "OK",
                               "application/json", body);
        }
        else if (strcmp(path, "/health") == 0 || strcmp(path, "/health/") == 0) {
            /* Health check */
            strcpy(body, "{\"status\": \"ok\", \"service\": \"thermostat-api\"}");
            build_http_response(response, sizeof(response), 200, "OK",
                               "application/json", body);
        }
        else if (strcmp(path, "/") == 0) {
            /* Root - return API info */
            strcpy(body,
                "{\n"
                "  \"service\": \"thermostat-api\",\n"
                "  \"endpoints\": [\n"
                "    {\"method\": \"GET\", \"path\": \"/api/state\", \"description\": \"Get thermostat state\"},\n"
                "    {\"method\": \"POST\", \"path\": \"/api/control\", \"description\": \"Set mode and/or temperature\"},\n"
                "    {\"method\": \"GET\", \"path\": \"/health\", \"description\": \"Health check\"}\n"
                "  ]\n"
                "}\n");
            build_http_response(response, sizeof(response), 200, "OK",
                               "application/json", body);
        }
        else {
            /* 404 Not Found */
            strcpy(body, "{\"error\": \"Not found\"}");
            build_http_response(response, sizeof(response), 404, "Not Found",
                               "application/json", body);
        }
    }
    /* Route POST requests */
    else if (strcmp(method, "POST") == 0) {
        if (strcmp(path, "/api/control") == 0 || strcmp(path, "/api/control/") == 0) {
            /* Find request body (after \r\n\r\n) */
            char *body_start = strstr(request, "\r\n\r\n");
            if (body_start) {
                body_start += 4;

                int mode = 0, temperature = 0;
                if (parse_control_json(body_start, &mode, &temperature) == 0) {
                    char error_msg[256] = {0};
                    int success = 1;

                    /* Handle temperature change first */
                    if (temperature > 0) {
                        if (set_temperature(temperature, error_msg, sizeof(error_msg)) != 0) {
                            success = 0;
                        }
                    }

                    /* Small delay between temperature and mode to let device process */
                    if (success && mode > 0 && temperature > 0) {
                        usleep(500000);  /* 500ms delay */
                    }

                    /* Handle mode change if provided */
                    if (success && mode > 0) {
                        if (set_mode(mode, error_msg, sizeof(error_msg)) != 0) {
                            success = 0;
                        }
                    }

                    if (success) {
                        /* Build success response */
                        char mode_str[64] = "";
                        char temp_str[64] = "";
                        if (mode > 0) {
                            snprintf(mode_str, sizeof(mode_str),
                                "  \"mode\": %d,\n"
                                "  \"mode_name\": \"%s\",\n",
                                mode, mode == MODE_HEAT ? "heat" : "cool");
                        }
                        if (temperature > 0) {
                            snprintf(temp_str, sizeof(temp_str),
                                "  \"temperature\": %d,\n", temperature);
                        }
                        snprintf(body, sizeof(body),
                            "{\n"
                            "  \"success\": true,\n"
                            "%s%s"
                            "  \"message\": \"Control command sent\"\n"
                            "}\n",
                            mode_str, temp_str);
                        build_http_response(response, sizeof(response), 200, "OK",
                                           "application/json", body);
                    } else {
                        /* IPC error */
                        snprintf(body, sizeof(body),
                            "{\"error\": \"%s\"}", error_msg);
                        build_http_response(response, sizeof(response), 500, "Internal Server Error",
                                           "application/json", body);
                    }
                } else {
                    /* Parse error */
                    strcpy(body, "{\"error\": \"Both mode and temperature required. Expected: {\\\"mode\\\": 1|2, \\\"temperature\\\": 60-86}\"}");
                    build_http_response(response, sizeof(response), 400, "Bad Request",
                                       "application/json", body);
                }
            } else {
                strcpy(body, "{\"error\": \"Missing request body\"}");
                build_http_response(response, sizeof(response), 400, "Bad Request",
                                   "application/json", body);
            }
        }
        else {
            /* 404 Not Found */
            strcpy(body, "{\"error\": \"Not found\"}");
            build_http_response(response, sizeof(response), 404, "Not Found",
                               "application/json", body);
        }
    }
    else {
        /* Method not allowed */
        strcpy(body, "{\"error\": \"Method not allowed\"}");
        build_http_response(response, sizeof(response), 405, "Method Not Allowed",
                           "application/json", body);
    }

    /* Send response */
    send(client_fd, response, strlen(response), 0);
    close(client_fd);
}

/* Daemonize the process */
void daemonize(void) {
    pid_t pid = fork();
    if (pid < 0) {
        perror("fork");
        exit(1);
    }
    if (pid > 0) {
        /* Parent exits */
        printf("Daemon started with PID %d\n", pid);
        exit(0);
    }

    /* Child continues */
    setsid();

    /* Redirect stdio to /dev/null */
    freopen("/dev/null", "r", stdin);
    freopen("/dev/null", "w", stdout);
    freopen("/dev/null", "w", stderr);
}

void print_usage(const char *prog) {
    printf("Thermostat HTTP API Daemon\n\n");
    printf("Usage: %s [options]\n\n", prog);
    printf("Options:\n");
    printf("  -p PORT    Listen port (default: %d)\n", DEFAULT_PORT);
    printf("  -d         Daemonize (run in background)\n");
    printf("  -h         Show this help\n");
    printf("\n");
    printf("Endpoints:\n");
    printf("  GET  /api/state    - Returns thermostat state as JSON\n");
    printf("  POST /api/control  - Set mode and temperature\n");
    printf("       Body: {\"mode\": 1|2, \"temperature\": 60-86}\n");
    printf("       mode: 1=heat, 2=cool (required)\n");
    printf("       temperature: 60-86 (required)\n");
    printf("  GET  /health       - Health check\n");
    printf("\n");
    printf("Examples:\n");
    printf("  # Set to cooling at 72\n");
    printf("  curl -X POST http://localhost:%d/api/control \\\n", DEFAULT_PORT);
    printf("       -H 'Content-Type: application/json' \\\n");
    printf("       -d '{\"mode\": 2, \"temperature\": 72}'\n");
    printf("\n");
    printf("  # Set to heating at 68\n");
    printf("  curl -X POST http://localhost:%d/api/control \\\n", DEFAULT_PORT);
    printf("       -H 'Content-Type: application/json' \\\n");
    printf("       -d '{\"mode\": 1, \"temperature\": 68}'\n");
}

int main(int argc, char *argv[]) {
    int port = DEFAULT_PORT;
    int daemon_mode = 0;

    /* Parse arguments */
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-p") == 0 && i + 1 < argc) {
            port = atoi(argv[++i]);
        } else if (strcmp(argv[i], "-d") == 0) {
            daemon_mode = 1;
        } else if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
            print_usage(argv[0]);
            return 0;
        }
    }

    /* Set up signal handlers */
    signal(SIGINT, handle_signal);
    signal(SIGTERM, handle_signal);
    signal(SIGPIPE, SIG_IGN);

    /* Create socket */
    int server_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (server_fd < 0) {
        perror("socket");
        return 1;
    }

    /* Allow address reuse */
    int opt = 1;
    setsockopt(server_fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    /* Bind to port */
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = INADDR_ANY;
    addr.sin_port = htons(port);

    if (bind(server_fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        perror("bind");
        close(server_fd);
        return 1;
    }

    /* Listen */
    if (listen(server_fd, 10) < 0) {
        perror("listen");
        close(server_fd);
        return 1;
    }

    printf("Thermostat API server starting on port %d\n", port);
    printf("Endpoints:\n");
    printf("  GET  http://localhost:%d/api/state\n", port);
    printf("  POST http://localhost:%d/api/control\n", port);
    printf("  GET  http://localhost:%d/health\n", port);
    printf("\nPress Ctrl+C to stop.\n\n");

    /* Daemonize if requested (after printing startup info) */
    if (daemon_mode) {
        daemonize();
    }

    /* Accept loop */
    while (running) {
        struct sockaddr_in client_addr;
        socklen_t client_len = sizeof(client_addr);

        int client_fd = accept(server_fd, (struct sockaddr *)&client_addr, &client_len);
        if (client_fd < 0) {
            if (errno == EINTR) continue;  /* Signal interrupted */
            perror("accept");
            continue;
        }

        handle_request(client_fd);
    }

    printf("\nShutting down...\n");
    close(server_fd);
    return 0;
}
