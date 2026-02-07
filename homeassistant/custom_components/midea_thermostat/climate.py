"""Climate platform for Midea Thermostat."""

from __future__ import annotations

import logging
from datetime import timedelta
from typing import Any

import aiohttp
import async_timeout

from homeassistant.components.climate import (
    ClimateEntity,
    ClimateEntityFeature,
    HVACAction,
    HVACMode,
)
from homeassistant.config_entries import ConfigEntry
from homeassistant.const import (
    ATTR_TEMPERATURE,
    CONF_HOST,
    CONF_NAME,
    CONF_PORT,
    UnitOfTemperature,
)
from homeassistant.core import HomeAssistant
from homeassistant.helpers.aiohttp_client import async_get_clientsession
from homeassistant.helpers.entity_platform import AddEntitiesCallback
import homeassistant.helpers.config_validation as cv
from homeassistant.helpers.typing import ConfigType, DiscoveryInfoType
import voluptuous as vol

from .const import (
    DOMAIN,
    DEFAULT_PORT,
    DEFAULT_NAME,
    DEFAULT_SCAN_INTERVAL,
    API_STATE_ENDPOINT,
    API_CONTROL_ENDPOINT,
    MODE_MAP,
    HA_MODE_TO_API,
    MIN_TEMP,
    MAX_TEMP,
    TEMP_STEP,
)

_LOGGER = logging.getLogger(__name__)

SCAN_INTERVAL = timedelta(seconds=DEFAULT_SCAN_INTERVAL)

# YAML configuration schema
PLATFORM_SCHEMA = cv.PLATFORM_SCHEMA.extend(
    {
        vol.Required(CONF_HOST): cv.string,
        vol.Optional(CONF_PORT, default=DEFAULT_PORT): cv.port,
        vol.Optional(CONF_NAME, default=DEFAULT_NAME): cv.string,
    }
)


async def async_setup_platform(
    hass: HomeAssistant,
    config: ConfigType,
    async_add_entities: AddEntitiesCallback,
    discovery_info: DiscoveryInfoType | None = None,
) -> None:
    """Set up the Midea Thermostat climate platform from YAML."""
    host = config[CONF_HOST]
    port = config.get(CONF_PORT, DEFAULT_PORT)
    name = config.get(CONF_NAME, DEFAULT_NAME)

    session = async_get_clientsession(hass)
    thermostat = MideaThermostat(hass, session, host, port, name)

    async_add_entities([thermostat], True)


async def async_setup_entry(
    hass: HomeAssistant,
    config_entry: ConfigEntry,
    async_add_entities: AddEntitiesCallback,
) -> None:
    """Set up the Midea Thermostat climate platform from config entry."""
    config = hass.data[DOMAIN][config_entry.entry_id]
    host = config[CONF_HOST]
    port = config.get(CONF_PORT, DEFAULT_PORT)
    name = config.get(CONF_NAME, DEFAULT_NAME)

    session = async_get_clientsession(hass)
    thermostat = MideaThermostat(hass, session, host, port, name)

    async_add_entities([thermostat], True)


class MideaThermostat(ClimateEntity):
    """Representation of a Midea Thermostat."""

    _attr_has_entity_name = True
    _attr_temperature_unit = UnitOfTemperature.FAHRENHEIT
    _attr_hvac_modes = [
        HVACMode.OFF,
        HVACMode.HEAT,
        HVACMode.COOL,
        HVACMode.HEAT_COOL,
    ]
    _attr_supported_features = (
        ClimateEntityFeature.TARGET_TEMPERATURE
        | ClimateEntityFeature.TARGET_TEMPERATURE_RANGE
    )
    _attr_min_temp = MIN_TEMP
    _attr_max_temp = MAX_TEMP
    _attr_target_temperature_step = TEMP_STEP

    def __init__(
        self,
        hass: HomeAssistant,
        session: aiohttp.ClientSession,
        host: str,
        port: int,
        name: str,
    ) -> None:
        """Initialize the thermostat."""
        self._hass = hass
        self._session = session
        self._host = host
        self._port = port
        self._attr_name = name
        self._attr_unique_id = f"midea_thermostat_{host.replace('.', '_')}"

        # State attributes
        self._current_temperature: float | None = None
        self._current_humidity: float | None = None
        self._target_temperature: float | None = None  # Active setpoint
        self._target_temperature_high: float | None = None  # Cool limit (auto mode)
        self._target_temperature_low: float | None = None   # Heat setpoint (auto mode)
        self._hvac_mode: HVACMode = HVACMode.OFF
        self._hvac_action: HVACAction = HVACAction.IDLE
        self._fan_mode: int = 0
        self._available: bool = False

    @property
    def available(self) -> bool:
        """Return True if entity is available."""
        return self._available

    @property
    def current_temperature(self) -> float | None:
        """Return the current temperature."""
        return self._current_temperature

    @property
    def current_humidity(self) -> float | None:
        """Return the current humidity."""
        return self._current_humidity

    @property
    def target_temperature(self) -> float | None:
        """Return the target temperature."""
        return self._target_temperature

    @property
    def target_temperature_high(self) -> float | None:
        """Return the upper bound target temperature (for auto mode)."""
        return self._target_temperature_high

    @property
    def target_temperature_low(self) -> float | None:
        """Return the lower bound target temperature (for auto mode)."""
        return self._target_temperature_low

    @property
    def hvac_mode(self) -> HVACMode:
        """Return the current HVAC mode."""
        return self._hvac_mode

    @property
    def hvac_action(self) -> HVACAction | None:
        """Return the current HVAC action."""
        return self._hvac_action

    async def async_update(self) -> None:
        """Fetch new state data from the thermostat."""
        url = f"http://{self._host}:{self._port}{API_STATE_ENDPOINT}"

        try:
            async with async_timeout.timeout(10):
                async with self._session.get(url) as response:
                    if response.status == 200:
                        data = await response.json()
                        self._process_state(data)
                        self._available = True
                    else:
                        _LOGGER.warning(
                            "Failed to get thermostat state: HTTP %s",
                            response.status
                        )
                        self._available = False
        except aiohttp.ClientError as err:
            _LOGGER.warning("Error connecting to thermostat: %s", err)
            self._available = False
        except TimeoutError:
            _LOGGER.warning("Timeout connecting to thermostat")
            self._available = False

    def _process_state(self, data: dict) -> None:
        """Process state data from the API."""
        # Current temperature and humidity
        self._current_temperature = data.get("current_temp")
        self._current_humidity = data.get("humidity")

        # HVAC mode
        mode_id = data.get("mode_id", 0)
        mode_str = MODE_MAP.get(mode_id, "off")
        self._hvac_mode = HVACMode(mode_str) if mode_str != "off" else HVACMode.OFF

        # Target temperatures
        setpoint = data.get("setpoint")      # Active setpoint regardless of mode
        heat_limit = data.get("heat_limit")  # Lower limit (for auto mode)
        cool_limit = data.get("cool_limit")  # Upper limit (for auto mode)

        if self._hvac_mode == HVACMode.HEAT:
            self._target_temperature = setpoint
            self._target_temperature_high = None
            self._target_temperature_low = None
        elif self._hvac_mode == HVACMode.COOL:
            self._target_temperature = setpoint
            self._target_temperature_high = None
            self._target_temperature_low = None
        elif self._hvac_mode == HVACMode.HEAT_COOL:
            # Auto mode uses range
            self._target_temperature = None
            self._target_temperature_high = cool_limit
            self._target_temperature_low = heat_limit
        else:
            self._target_temperature = None
            self._target_temperature_high = None
            self._target_temperature_low = None

        # HVAC action (what it's currently doing)
        compressor_running = data.get("compressor_running", False)
        if compressor_running:
            if self._hvac_mode == HVACMode.COOL:
                self._hvac_action = HVACAction.COOLING
            elif self._hvac_mode == HVACMode.HEAT:
                self._hvac_action = HVACAction.HEATING
            else:
                self._hvac_action = HVACAction.IDLE
        else:
            if self._hvac_mode == HVACMode.OFF:
                self._hvac_action = HVACAction.OFF
            else:
                self._hvac_action = HVACAction.IDLE

        # Fan mode (for future use)
        self._fan_mode = data.get("fan_mode", 0)

    async def _send_control(self, mode: int, temperature: int) -> bool:
        """Send control command to thermostat API.

        Args:
            mode: HVAC mode (1=heat, 2=cool). Required.
            temperature: Target temperature in Fahrenheit. Required.

        Both mode and temperature are required for reliable operation.
        Returns True on success, False on failure.
        """
        url = f"http://{self._host}:{self._port}{API_CONTROL_ENDPOINT}"
        payload = {"mode": mode, "temperature": temperature}

        try:
            async with async_timeout.timeout(10):
                async with self._session.post(url, json=payload) as response:
                    if response.status == 200:
                        data = await response.json()
                        _LOGGER.info(
                            "Control command sent: mode=%s, temp=%s, response=%s",
                            mode, temperature, data
                        )
                        return True
                    else:
                        text = await response.text()
                        _LOGGER.error(
                            "Control command failed: HTTP %s - %s",
                            response.status, text
                        )
                        return False
        except aiohttp.ClientError as err:
            _LOGGER.error("Error sending control command: %s", err)
            return False
        except TimeoutError:
            _LOGGER.error("Timeout sending control command")
            return False

    async def async_set_temperature(self, **kwargs: Any) -> None:
        """Set new target temperature."""
        temperature = kwargs.get(ATTR_TEMPERATURE)
        target_temp_low = kwargs.get("target_temp_low")
        target_temp_high = kwargs.get("target_temp_high")

        # API requires both mode and temperature, so we always send current mode
        if self._hvac_mode == HVACMode.HEAT:
            if temperature is not None:
                temp = int(temperature)
                await self._send_control(1, temp)  # mode 1 = heat
                self._target_temperature = float(temp)
        elif self._hvac_mode == HVACMode.COOL:
            if temperature is not None:
                temp = int(temperature)
                await self._send_control(2, temp)  # mode 2 = cool
                self._target_temperature = float(temp)
        elif self._hvac_mode == HVACMode.HEAT_COOL:
            # Auto mode - set both if provided
            if target_temp_low is not None:
                await self._send_control(1, int(target_temp_low))
                self._target_temperature_low = float(target_temp_low)
            if target_temp_high is not None:
                await self._send_control(2, int(target_temp_high))
                self._target_temperature_high = float(target_temp_high)

        # Schedule an update to get the new state
        await self.async_update()

    async def async_set_hvac_mode(self, hvac_mode: HVACMode) -> None:
        """Set new HVAC mode.

        API requires both mode and temperature, so we use current setpoint.
        """
        api_mode = HA_MODE_TO_API.get(hvac_mode.value)

        if api_mode is None or api_mode == 0:
            _LOGGER.warning("Mode %s not supported for control", hvac_mode)
            return

        if api_mode not in (1, 2):
            _LOGGER.warning("Mode %s (api_mode=%s) not supported", hvac_mode, api_mode)
            return

        # Determine temperature to use with mode change
        if api_mode == 1:  # Heat
            temp = int(self._target_temperature_low or self._target_temperature or 70)
        else:  # Cool
            temp = int(self._target_temperature_high or self._target_temperature or 72)

        if await self._send_control(api_mode, temp):
            self._hvac_mode = hvac_mode
            self._target_temperature = float(temp)
            await self.async_update()

    @property
    def extra_state_attributes(self) -> dict[str, Any]:
        """Return additional state attributes."""
        return {
            "fan_mode": self._fan_mode,
            "integration": DOMAIN,
        }
