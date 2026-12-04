"""BLE-MIDI 1.0 transport (server and client) over ESPHome's BLE stack."""

import logging

import esphome.codegen as cg
from esphome.components import ble_client, esp32_ble, esp32_ble_server, midi
import esphome.config_validation as cv
from esphome.const import CONF_ID, CONF_TYPE, PLATFORM_ESP32
from esphome.core import CORE
import esphome.final_validate as fv
from esphome.types import ConfigType

_LOGGER = logging.getLogger(__name__)

CODEOWNERS = ["@bibach"]
DOMAIN = "midi_ble"
MULTI_CONF = True
# Auto-loading midi_ble (e.g., from the deprecated ble_midi wrapper) must not create a default port.
MULTI_CONF_NO_DEFAULT = True

# Platform-to-BLE-backend mapping (mirrors ESPHome's improv_ble pattern so future platforms
# such as Zephyr/nRF52 can be added alongside ESP32 without breaking the YAML API).
BLE_SERVER_BACKENDS: dict[str, str] = {
    PLATFORM_ESP32: "esp32_ble_server",
}
BLE_CLIENT_BACKENDS: dict[str, str] = {
    PLATFORM_ESP32: "ble_client",
}

CONF_BLE_CLIENT_ID = "ble_client_id"
CONF_BLE_ID = "ble_id"
CONF_BLE_SERVER_ID = "ble_server_id"
CONF_MAX_PACKETS_PER_LOOP = "max_packets_per_loop"
CONF_MTU = "mtu"
CONF_PAIR = "pair"
CONF_PRIORITY_ADVERTISING = "priority_advertising"
CONF_REQUEST_LOW_LATENCY = "request_low_latency"
CONF_SECURITY = "security"
CONF_TX_BUFFER_BYTES = "tx_buffer_bytes"

TYPE_SERVER = "server"
TYPE_CLIENT = "client"

DEFAULT_MTU = 247
DEFAULT_MAX_PACKETS_PER_LOOP = 8
DEFAULT_TX_BUFFER_MIN_BYTES = 256
TX_BUFFER_HEADROOM_BYTES = 128

_KEY_SERVER_VALIDATED = "midi_ble_server_validated"
_KEY_CLIENTS_VALIDATED = "midi_ble_clients_validated"

midi_ble_ns = cg.esphome_ns.namespace("midi_ble")
MidiBleServerPort = midi_ble_ns.class_("MidiBleServerPort", cg.Component, midi.MidiPort)
MidiBleClientPort = midi_ble_ns.class_(
    "MidiBleClientPort", cg.Component, ble_client.BLEClientNode, midi.MidiPort
)
BleSecurity = midi_ble_ns.enum("BleSecurity", is_class=True)

SECURITY_MODES = {
    "none": BleSecurity.NONE,
    "encrypted": BleSecurity.ENCRYPTED,
    "encrypted_mitm": BleSecurity.ENCRYPTED_MITM,
}

_BONDING_AUTH_MODES = {"bond", "bond_mitm", "sc_bond", "sc_mitm_bond"}
_MITM_AUTH_MODES = {"mitm", "bond_mitm", "sc_mitm", "sc_mitm_bond"}


def _entry_role(entry: ConfigType) -> str:
    if CONF_TYPE in entry:
        return entry[CONF_TYPE]
    if CONF_BLE_CLIENT_ID in entry:
        return TYPE_CLIENT
    return TYPE_SERVER


def AUTO_LOAD(config: list[ConfigType] | ConfigType | None = None) -> list[str]:
    """Load only the BLE backend(s) needed by the configured `midi_ble` entries."""
    loads: list[str] = ["midi"]
    target = CORE.target_platform

    if config is None:
        if server_backend := BLE_SERVER_BACKENDS.get(target):
            loads.append(server_backend)
        if client_backend := BLE_CLIENT_BACKENDS.get(target):
            loads.append(client_backend)
        return loads

    entries = [config] if isinstance(config, dict) else list(config)
    roles = {_entry_role(entry) for entry in entries}
    if TYPE_SERVER in roles:
        if server_backend := BLE_SERVER_BACKENDS.get(target):
            loads.append(server_backend)
    if TYPE_CLIENT in roles:
        if client_backend := BLE_CLIENT_BACKENDS.get(target):
            loads.append(client_backend)
    return loads


_COMMON_BLE_SCHEMA = (
    cv.Schema(
        {
            cv.GenerateID(CONF_BLE_ID): cv.use_id(esp32_ble.ESP32BLE),
            cv.Optional(CONF_TX_BUFFER_BYTES): cv.int_range(min=64, max=8192),
            cv.Optional(
                CONF_MAX_PACKETS_PER_LOOP, default=DEFAULT_MAX_PACKETS_PER_LOOP
            ): cv.int_range(min=1, max=64),
            cv.Optional(CONF_REQUEST_LOW_LATENCY, default=True): cv.boolean,
        }
    )
    .extend(midi.midi_port_schema(warn_on_self_thru=True))
    .extend(cv.COMPONENT_SCHEMA)
)

_SERVER_SCHEMA = _COMMON_BLE_SCHEMA.extend(
    {
        cv.GenerateID(): cv.declare_id(MidiBleServerPort),
        cv.GenerateID(CONF_BLE_SERVER_ID): cv.use_id(esp32_ble_server.BLEServer),
        cv.Optional(CONF_TYPE, default=TYPE_SERVER): cv.one_of(TYPE_SERVER, lower=True),
        cv.Optional(CONF_SECURITY, default="none"): cv.enum(SECURITY_MODES, lower=True),
        cv.Optional(CONF_MTU, default=DEFAULT_MTU): cv.int_range(min=23, max=517),
        cv.Optional(CONF_PRIORITY_ADVERTISING, default=True): cv.boolean,
    }
)

_CLIENT_SCHEMA = _COMMON_BLE_SCHEMA.extend(
    {
        cv.GenerateID(): cv.declare_id(MidiBleClientPort),
        cv.Optional(CONF_TYPE, default=TYPE_CLIENT): cv.one_of(TYPE_CLIENT, lower=True),
        cv.Optional(CONF_PAIR, default=False): cv.boolean,
    }
).extend(ble_client.BLE_CLIENT_SCHEMA)


def _validate_ble_port(config: ConfigType) -> ConfigType:
    if not isinstance(config, dict):
        raise cv.Invalid("midi_ble entry must be a mapping")
    config = dict(config)
    if CONF_TYPE not in config:
        if CONF_BLE_CLIENT_ID in config:
            config[CONF_TYPE] = TYPE_CLIENT
        else:
            port_label = config.get(CONF_ID, "<unnamed>")
            _LOGGER.warning(
                "midi_ble '%s': 'type' not specified; defaulting to 'server'. "
                "Set 'type: server' explicitly to silence this warning.",
                port_label,
            )
            config[CONF_TYPE] = TYPE_SERVER

    role = config[CONF_TYPE]
    if role == TYPE_SERVER:
        return _SERVER_SCHEMA(config)
    if role == TYPE_CLIENT:
        return _CLIENT_SCHEMA(config)
    raise cv.Invalid(
        f"Invalid midi_ble 'type': '{role}' (expected '{TYPE_SERVER}' or '{TYPE_CLIENT}')",
        path=[CONF_TYPE],
    )


CONFIG_SCHEMA = cv.All(
    cv.only_on(list(BLE_SERVER_BACKENDS | BLE_CLIENT_BACKENDS)),
    _validate_ble_port,
)


def _final_validate_server(config: ConfigType, fconf: ConfigType) -> None:
    ble_conf = fconf.get(esp32_ble.DOMAIN, {})
    server_conf = fconf.get(esp32_ble_server.DOMAIN, {})
    sec = config[CONF_SECURITY]
    auth_mode = ble_conf.get(esp32_ble.CONF_AUTH_REQ_MODE)
    io_cap = ble_conf.get(esp32_ble.CONF_IO_CAPABILITY, "none")

    if sec == "encrypted":
        if auth_mode is None:
            raise cv.Invalid(
                "midi_ble 'security: encrypted' requires 'auth_req_mode' to be configured "
                "under 'esp32_ble:' (e.g., 'auth_req_mode: sc_bond') so ESPHome's BLE server "
                "enables its security/pairing handler.",
                path=[CONF_SECURITY],
            )
        if auth_mode not in _BONDING_AUTH_MODES:
            _LOGGER.warning(
                "midi_ble '%s': 'security: encrypted' with esp32_ble 'auth_req_mode: %s' "
                "does not enable bonding; Apple iOS/iPadOS/macOS CoreMIDI expects bonding "
                "(recommended: 'auth_req_mode: sc_bond').",
                config[CONF_ID],
                auth_mode,
            )
    elif sec == "encrypted_mitm":
        if auth_mode is None or auth_mode not in _MITM_AUTH_MODES:
            raise cv.Invalid(
                "midi_ble 'security: encrypted_mitm' requires an MITM 'auth_req_mode' under "
                "'esp32_ble:' (e.g., 'auth_req_mode: sc_mitm_bond').",
                path=[CONF_SECURITY],
            )
        has_passkey = esp32_ble_server.CONF_PASSKEY in server_conf
        if io_cap == "none" and not has_passkey:
            raise cv.Invalid(
                "midi_ble 'security: encrypted_mitm' requires either 'esp32_ble.io_capability' "
                "other than 'none' or a static 'passkey' under 'esp32_ble_server:'.",
                path=[CONF_SECURITY],
            )


def validate_unique_ble_client_ids(fconf: ConfigType) -> None:
    """Reject duplicate ble_client_id bindings across midi_ble clients and ble_midi wrappers."""
    if _KEY_CLIENTS_VALIDATED in fconf.data:
        return
    fconf.data[_KEY_CLIENTS_VALIDATED] = True

    seen: dict[str, str] = {}
    client_entries: list[tuple[str, ConfigType]] = [
        (DOMAIN, c) for c in fconf.get(DOMAIN, []) if c[CONF_TYPE] == TYPE_CLIENT
    ]
    client_entries.extend(("ble_midi", c) for c in fconf.get("ble_midi", []))

    for source_domain, entry in client_entries:
        client_id = str(entry[CONF_BLE_CLIENT_ID])
        label = f"{source_domain} '{entry[CONF_ID]}'"
        if client_id in seen:
            raise cv.Invalid(
                f"BLE client '{client_id}' is referenced by both {seen[client_id]} and {label}; "
                "at most one BLE-MIDI client port may attach to each 'ble_client'."
            )
        seen[client_id] = label


def _final_validate(config: ConfigType) -> ConfigType:
    fconf = fv.full_config.get()
    if _KEY_SERVER_VALIDATED not in fconf.data:
        all_configs = fconf.get(DOMAIN, [])
        server_configs = [c for c in all_configs if c[CONF_TYPE] == TYPE_SERVER]
        if len(server_configs) > 1:
            raise cv.Invalid(
                "At most one 'midi_ble' entry with 'type: server' is supported "
                "(BLE-MIDI 1.0 defines a single GATT service per peripheral)."
            )
        fconf.data[_KEY_SERVER_VALIDATED] = True

    validate_unique_ble_client_ids(fconf)

    if config[CONF_TYPE] == TYPE_SERVER:
        _final_validate_server(config, fconf)

    return midi.final_validate_midi_port(config)


FINAL_VALIDATE_SCHEMA = _final_validate


def resolve_tx_buffer_bytes(
    sysex_max_length: int,
    *,
    tx_enabled: bool = True,
    configured: int | None = None,
) -> int:
    """Compute TX queue byte capacity from direction, explicit override, or worst-case SysEx size."""
    if not tx_enabled:
        return 0
    if configured is not None:
        return configured
    # Worst-case BLE-MIDI 1.0 expansion at minimum MTU (20B payload): ~17 SysEx bytes per 23B queue record.
    worst_case_sysex = ((sysex_max_length + 16) // 17) * 23 + 32
    return max(DEFAULT_TX_BUFFER_MIN_BYTES, worst_case_sysex + TX_BUFFER_HEADROOM_BYTES)


def _resolve_tx_buffer_bytes(config: ConfigType) -> int:
    _, tx_enabled = midi.resolve_port_direction(config[CONF_ID], CORE.config)
    return resolve_tx_buffer_bytes(
        config[midi.CONF_SYSEX_MAX_LENGTH],
        tx_enabled=tx_enabled,
        configured=config.get(CONF_TX_BUFFER_BYTES),
    )


async def to_code(config: ConfigType) -> None:
    tx_bytes = _resolve_tx_buffer_bytes(config)
    ble_var = await cg.get_variable(config[CONF_BLE_ID])

    if config[CONF_TYPE] == TYPE_SERVER:
        cg.add_define("USE_MIDI_BLE_SERVER")
        var = cg.new_Pvariable(config[CONF_ID])
        await cg.register_component(var, config)

        server_var = await cg.get_variable(config[CONF_BLE_SERVER_ID])
        cg.add(var.set_ble_server(server_var))
        esp32_ble.register_gatts_event_handler(ble_var, var)
        esp32_ble.register_ble_status_event_handler(ble_var, var)

        cg.add(var.set_security(config[CONF_SECURITY]))
        cg.add(var.set_mtu(config[CONF_MTU]))
        cg.add(var.set_tx_buffer_bytes(tx_bytes))
        cg.add(var.set_max_packets_per_loop(config[CONF_MAX_PACKETS_PER_LOOP]))
        cg.add(var.set_request_low_latency(config[CONF_REQUEST_LOW_LATENCY]))
        cg.add(var.set_priority_advertising(config[CONF_PRIORITY_ADVERTISING]))
        await midi.register_midi_port(var, config)
    else:
        cg.add_define("USE_MIDI_BLE_CLIENT")
        var = cg.new_Pvariable(config[CONF_ID])
        await cg.register_component(var, config)
        await ble_client.register_ble_node(var, config)
        esp32_ble.register_ble_status_event_handler(ble_var, var)
        cg.add(var.set_pair(config[CONF_PAIR]))
        cg.add(var.set_tx_buffer_bytes(tx_bytes))
        cg.add(var.set_max_packets_per_loop(config[CONF_MAX_PACKETS_PER_LOOP]))
        cg.add(var.set_request_low_latency(config[CONF_REQUEST_LOW_LATENCY]))
        await midi.register_midi_port(var, config)
