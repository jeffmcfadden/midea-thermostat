"""Constants for Midea Thermostat integration."""

DOMAIN = "midea_thermostat"

# Configuration keys
CONF_HOST = "host"
CONF_PORT = "port"
CONF_NAME = "name"

# Defaults
DEFAULT_PORT = 8080
DEFAULT_NAME = "Thermostat"
DEFAULT_SCAN_INTERVAL = 30

# API endpoints
API_STATE_ENDPOINT = "/api/state"
API_CONTROL_ENDPOINT = "/api/control"
API_HEALTH_ENDPOINT = "/health"

# Mode mapping from API to Home Assistant
# API: 0=off, 1=heat, 2=cool, 3=auto
MODE_MAP = {
    0: "off",
    1: "heat",
    2: "cool",
    3: "heat_cool",  # HA uses heat_cool for auto
}

# Reverse mapping for control (future use)
HA_MODE_TO_API = {
    "off": 0,
    "heat": 1,
    "cool": 2,
    "heat_cool": 3,
    "auto": 3,
}

# Temperature limits (from device config)
MIN_TEMP = 60
MAX_TEMP = 86
TEMP_STEP = 1
