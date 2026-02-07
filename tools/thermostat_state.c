/*
 * Thermostat State Reader
 *
 * Reads current thermostat state from log files and outputs JSON.
 * This is a read-only tool - it does not modify any settings.
 *
 * Cross-compile: zig cc -target arm-linux-musleabihf -static -o thermostat_state thermostat_state.c
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <unistd.h>
#include <time.h>

#define LOG_FILE "/tmp/.lastlog"
#define LOG_FILE_OLD "/tmp/.lastlog.old"
#define MAX_LINE 2048

/* Thermostat state structure */
struct thermostat_state {
    /* Temperatures */
    float current_temp;      /* Current room temperature */
    float humidity;          /* Current humidity */
    float heat_setpoint;     /* Heating setpoint (temp_zone_lower_limit) */
    float cool_setpoint;     /* Cooling setpoint (temp_set when cooling) */
    float cool_limit;        /* Cooling max limit (temp_zone_upper_limit) */

    /* Mode */
    int mode;                /* 0=off, 1=heat, 2=cool, 3=auto */
    int fan_mode;            /* Fan setting */
    int compressor_state;    /* Compressor running */

    /* System */
    int wifi_connected;
    int wifi_rssi;

    /* Timestamps */
    char last_update[32];

    /* Flags for what we've found */
    int have_temp;
    int have_humidity;
    int have_mode;
    int have_setpoints;
};

/* Parse a line for sensor data */
/* Example: sensor->f_temp = 68.027000  sensor->humi_val = 25.209999 */
int parse_sensor_line(const char *line, struct thermostat_state *state) {
    float temp, humi;
    if (strstr(line, "sensor->f_temp") &&
        sscanf(strstr(line, "f_temp"), "f_temp = %f", &temp) == 1) {
        state->current_temp = temp;
        state->have_temp = 1;

        if (strstr(line, "humi_val") &&
            sscanf(strstr(line, "humi_val"), "humi_val = %f", &humi) == 1) {
            state->humidity = humi;
            state->have_humidity = 1;
        }
        return 1;
    }
    return 0;
}

/* Parse temperature after compensation */
/* Example: t_after_comp = 65.498007 h_after_comp = 28.112576 */
int parse_comp_line(const char *line, struct thermostat_state *state) {
    float temp, humi;
    if (strstr(line, "t_after_comp") &&
        sscanf(strstr(line, "t_after_comp"), "t_after_comp = %f", &temp) == 1) {
        state->current_temp = temp;
        state->have_temp = 1;

        if (strstr(line, "h_after_comp") &&
            sscanf(strstr(line, "h_after_comp"), "h_after_comp = %f", &humi) == 1) {
            state->humidity = humi;
            state->have_humidity = 1;
        }
        return 1;
    }
    return 0;
}

/* Parse 24V terminal state */
/* Example: cpTempUnit:1 Tt:65.108078 Thigh:80 Tlow:70 Ts:71 */
int parse_24v_line(const char *line, struct thermostat_state *state) {
    float tt, thigh, tlow, ts;
    if (strstr(line, "Tt:") && strstr(line, "Thigh:")) {
        char *p = strstr(line, "Tt:");
        if (p && sscanf(p, "Tt:%f", &tt) == 1) {
            state->current_temp = tt;
            state->have_temp = 1;
        }
        p = strstr(line, "Thigh:");
        if (p && sscanf(p, "Thigh:%f", &thigh) == 1) {
            state->cool_limit = thigh;
        }
        p = strstr(line, "Tlow:");
        if (p && sscanf(p, "Tlow:%f", &tlow) == 1) {
            state->heat_setpoint = tlow;
        }
        p = strstr(line, "Ts:");
        if (p && sscanf(p, "Ts:%f", &ts) == 1) {
            state->cool_setpoint = ts;
            state->have_setpoints = 1;
        }
        return 1;
    }
    return 0;
}

/* Parse UI refresh line */
/* Example: mode=2, auto_state=0, fan_state=0, sensor_temp=6500, heatTemperValue=0, coolTemperValue=78, compressor_state=0 */
int parse_ui_refresh(const char *line, struct thermostat_state *state) {
    int mode, fan, comp, cool_val;
    if (strstr(line, "page_ui_refresh_background")) {
        char *p = strstr(line, "mode=");
        if (p && sscanf(p, "mode=%d", &mode) == 1) {
            state->mode = mode;
            state->have_mode = 1;
        }
        p = strstr(line, "fan_state=");
        if (p && sscanf(p, "fan_state=%d", &fan) == 1) {
            state->fan_mode = fan;
        }
        p = strstr(line, "compressor_state=");
        if (p && sscanf(p, "compressor_state=%d", &comp) == 1) {
            state->compressor_state = comp;
        }
        p = strstr(line, "coolTemperValue=");
        if (p && sscanf(p, "coolTemperValue=%d", &cool_val) == 1) {
            state->cool_setpoint = (float)cool_val;
            state->have_setpoints = 1;
        }
        return 1;
    }
    return 0;
}

/* Parse thermostat_dev_struct_save for setpoints */
/* Example: mode=2, elec_heat_only=0, temp_set=78.000000, temp_zone_lower_limit=70.000000, temp_zone_upper_limit=80.000000 */
int parse_struct_save(const char *line, struct thermostat_state *state) {
    int mode;
    float temp_set, lower, upper;
    if (strstr(line, "thermostat_dev_struct_save")) {
        char *p = strstr(line, "mode=");
        if (p && sscanf(p, "mode=%d", &mode) == 1) {
            state->mode = mode;
            state->have_mode = 1;
        }
        p = strstr(line, "temp_set=");
        if (p && sscanf(p, "temp_set=%f", &temp_set) == 1) {
            if (state->mode == 1) {
                state->heat_setpoint = temp_set;
            } else {
                state->cool_setpoint = temp_set;
            }
            state->have_setpoints = 1;
        }
        p = strstr(line, "temp_zone_lower_limit=");
        if (p && sscanf(p, "temp_zone_lower_limit=%f", &lower) == 1) {
            state->heat_setpoint = lower;
        }
        p = strstr(line, "temp_zone_upper_limit=");
        if (p && sscanf(p, "temp_zone_upper_limit=%f", &upper) == 1) {
            state->cool_limit = upper;
        }
        return 1;
    }
    return 0;
}

/* Parse wifi state */
/* Example: wifi_connected:1, wifi_rssi:34 */
int parse_wifi_state(const char *line, struct thermostat_state *state) {
    int connected, rssi;
    if (strstr(line, "wifi_connected:")) {
        char *p = strstr(line, "wifi_connected:");
        if (p && sscanf(p, "wifi_connected:%d", &connected) == 1) {
            state->wifi_connected = connected;
        }
        p = strstr(line, "wifi_rssi:");
        if (p && sscanf(p, "wifi_rssi:%d", &rssi) == 1) {
            state->wifi_rssi = rssi;
        }
        return 1;
    }
    return 0;
}

/* Parse a log file and update state */
void parse_log_file(const char *filename, struct thermostat_state *state) {
    FILE *f = fopen(filename, "r");
    if (!f) return;

    char line[MAX_LINE];
    while (fgets(line, sizeof(line), f)) {
        /* Extract timestamp from line start */
        if (strlen(line) > 23) {
            strncpy(state->last_update, line, 23);
            state->last_update[23] = '\0';
        }

        parse_sensor_line(line, state);
        parse_comp_line(line, state);
        parse_24v_line(line, state);
        parse_ui_refresh(line, state);
        parse_struct_save(line, state);
        parse_wifi_state(line, state);
    }

    fclose(f);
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

/* Output state as JSON */
void output_json(struct thermostat_state *state) {
    printf("{\n");
    printf("  \"current_temp\": %.1f,\n", state->current_temp);
    printf("  \"humidity\": %.1f,\n", state->humidity);
    printf("  \"mode\": \"%s\",\n", mode_string(state->mode));
    printf("  \"mode_id\": %d,\n", state->mode);
    printf("  \"heat_setpoint\": %.0f,\n", state->heat_setpoint);
    printf("  \"cool_setpoint\": %.0f,\n", state->cool_setpoint);
    printf("  \"cool_limit\": %.0f,\n", state->cool_limit);
    printf("  \"fan_mode\": %d,\n", state->fan_mode);
    printf("  \"compressor_running\": %s,\n", state->compressor_state ? "true" : "false");
    printf("  \"wifi_connected\": %s,\n", state->wifi_connected ? "true" : "false");
    printf("  \"wifi_rssi\": %d,\n", state->wifi_rssi);
    printf("  \"last_update\": \"%s\"\n", state->last_update);
    printf("}\n");
}

/* Output state as plain text */
void output_text(struct thermostat_state *state) {
    printf("=== Thermostat State ===\n");
    printf("Current Temp:    %.1f°F\n", state->current_temp);
    printf("Humidity:        %.1f%%\n", state->humidity);
    printf("Mode:            %s (%d)\n", mode_string(state->mode), state->mode);
    printf("Heat Setpoint:   %.0f°F\n", state->heat_setpoint);
    printf("Cool Setpoint:   %.0f°F\n", state->cool_setpoint);
    printf("Cool Limit:      %.0f°F\n", state->cool_limit);
    printf("Fan Mode:        %d\n", state->fan_mode);
    printf("Compressor:      %s\n", state->compressor_state ? "Running" : "Off");
    printf("WiFi:            %s (RSSI: %d)\n",
           state->wifi_connected ? "Connected" : "Disconnected",
           state->wifi_rssi);
    printf("Last Update:     %s\n", state->last_update);
}

void print_usage(const char *prog) {
    printf("Usage: %s [options]\n\n", prog);
    printf("Options:\n");
    printf("  -j, --json     Output as JSON (default)\n");
    printf("  -t, --text     Output as plain text\n");
    printf("  -h, --help     Show this help\n");
    printf("\n");
    printf("Reads thermostat state from log files (read-only).\n");
}

int main(int argc, char *argv[]) {
    int output_mode = 0; /* 0=json, 1=text */

    /* Parse arguments */
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-j") == 0 || strcmp(argv[i], "--json") == 0) {
            output_mode = 0;
        } else if (strcmp(argv[i], "-t") == 0 || strcmp(argv[i], "--text") == 0) {
            output_mode = 1;
        } else if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
            print_usage(argv[0]);
            return 0;
        }
    }

    /* Initialize state */
    struct thermostat_state state = {0};

    /* Parse both log files (old first, then current for latest values) */
    parse_log_file(LOG_FILE_OLD, &state);
    parse_log_file(LOG_FILE, &state);

    /* Output */
    if (output_mode == 0) {
        output_json(&state);
    } else {
        output_text(&state);
    }

    return 0;
}
