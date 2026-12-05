"""Deprecated Python-only drop-in replacement for ESPHome core's `ble_midi` component.

Backed by `midi_ble::MidiBleClientPort` (`midi_ble` with `type: client`). Migrate to `midi_ble`,
which is a superset of `ble_midi` with full suite integration (`thru`, virtual ports, 1-16 channels,
multi-packet SysEx TX, real-time/aftertouch triggers, and `direction` support).
"""

import logging

from esphome import automation
import esphome.codegen as cg
from esphome.components import ble_client, esp32_ble, midi, midi_ble
import esphome.config_validation as cv
from esphome.const import (
    CONF_CHANNEL,
    CONF_DATA,
    CONF_ID,
    CONF_ON_CONNECT,
    CONF_ON_DISCONNECT,
    CONF_ON_MESSAGE,
    CONF_PAYLOAD,
    CONF_VALUE,
)
from esphome.core import Lambda
import esphome.final_validate as fv
from esphome.types import ConfigType

_LOGGER = logging.getLogger(__name__)

CODEOWNERS = ["@bibach"]
DEPENDENCIES = ["ble_client"]
AUTO_LOAD = ["midi", "midi_ble"]
DOMAIN = "ble_midi"
MULTI_CONF = True

CONF_CONTROL_NUMBER = "control_number"
CONF_MAX_SYSEX_SIZE = "max_sysex_size"
CONF_NOTE = "note"
CONF_ON_CONTROL_CHANGE = "on_control_change"
CONF_ON_NOTE_OFF = "on_note_off"
CONF_ON_NOTE_ON = "on_note_on"
CONF_ON_PITCH_BEND = "on_pitch_bend"
CONF_ON_PROGRAM_CHANGE = "on_program_change"
CONF_ON_SYSEX = "on_sysex"
CONF_PAIR = "pair"
CONF_PROGRAM = "program"
CONF_SYSEX_BUFFER_ID = "sysex_buffer_id"
CONF_VELOCITY = "velocity"

# Backed directly by midi_ble's C++ client class (no C++ sources in this component).
BLEMidi = midi_ble.MidiBleClientPort
ByteSpan = midi.ByteSpan

# Core `ble_midi` uses 0-15 MIDI channels (matching wire nibbles) and 0-127 data bytes.
midi_data_byte = cv.int_range(min=0, max=127)
midi_channel = cv.int_range(min=0, max=15)

_MSG_PARAMS = [(midi.MidiMessageConstRef, "esphome__msg")]
_NOTE_ARGS = [
    (cg.uint8, CONF_NOTE),
    (cg.uint8, CONF_VELOCITY),
    (cg.uint8, CONF_CHANNEL),
]
_BYTES_ARGS = [(ByteSpan, CONF_DATA)]
_BYTES_TRIGGERS = (CONF_ON_SYSEX, CONF_ON_MESSAGE)

_CALLBACK_AUTOMATIONS = (
    automation.CallbackAutomation(CONF_ON_CONNECT, "add_on_connect_callback"),
    automation.CallbackAutomation(CONF_ON_DISCONNECT, "add_on_disconnect_callback"),
    automation.CallbackAutomation(
        CONF_ON_NOTE_ON,
        "add_on_message_callback",
        _NOTE_ARGS,
        params=_MSG_PARAMS,
        when="esphome__msg.is_note_on()",
        forward=[
            "esphome__msg.note()",
            "esphome__msg.velocity()",
            "static_cast<uint8_t>(esphome__msg.channel() - 1)",
        ],
    ),
    automation.CallbackAutomation(
        CONF_ON_NOTE_OFF,
        "add_on_message_callback",
        _NOTE_ARGS,
        params=_MSG_PARAMS,
        when="esphome__msg.is_note_off(true)",
        forward=[
            "esphome__msg.note()",
            "esphome__msg.velocity()",
            "static_cast<uint8_t>(esphome__msg.channel() - 1)",
        ],
    ),
    automation.CallbackAutomation(
        CONF_ON_CONTROL_CHANGE,
        "add_on_message_callback",
        [
            (cg.uint8, CONF_CONTROL_NUMBER),
            (cg.uint8, CONF_VALUE),
            (cg.uint8, CONF_CHANNEL),
        ],
        params=_MSG_PARAMS,
        when="esphome__msg.type() == esphome::midi::MidiType::ControlChange",
        forward=[
            "esphome__msg.control()",
            "esphome__msg.value()",
            "static_cast<uint8_t>(esphome__msg.channel() - 1)",
        ],
    ),
    automation.CallbackAutomation(
        CONF_ON_PROGRAM_CHANGE,
        "add_on_message_callback",
        [(cg.uint8, CONF_PROGRAM), (cg.uint8, CONF_CHANNEL)],
        params=_MSG_PARAMS,
        when="esphome__msg.type() == esphome::midi::MidiType::ProgramChange",
        forward=[
            "esphome__msg.program()",
            "static_cast<uint8_t>(esphome__msg.channel() - 1)",
        ],
    ),
    automation.CallbackAutomation(
        CONF_ON_PITCH_BEND,
        "add_on_message_callback",
        [(cg.int16, CONF_VALUE), (cg.uint8, CONF_CHANNEL)],
        params=_MSG_PARAMS,
        when="esphome__msg.type() == esphome::midi::MidiType::PitchBend",
        forward=[
            "esphome__msg.pitch_bend()",
            "static_cast<uint8_t>(esphome__msg.channel() - 1)",
        ],
    ),
    automation.CallbackAutomation(
        CONF_ON_SYSEX,
        "add_on_message_callback",
        _BYTES_ARGS,
        params=_MSG_PARAMS,
        when=(
            "esphome__msg.is_sysex() && !esphome__msg.sysex_truncated && "
            "esphome__msg.sysex_data != nullptr && esphome__msg.sysex_length >= 2"
        ),
        forward=[
            "esphome::midi::ByteSpan(esphome__msg.sysex_data + 1, esphome__msg.sysex_length - 2)"
        ],
    ),
)

_ALL_TRIGGER_KEYS = (
    *(entry.conf_key for entry in _CALLBACK_AUTOMATIONS),
    CONF_ON_MESSAGE,
)


def _warn_deprecated(config: ConfigType) -> ConfigType:
    port_label = config.get(CONF_ID, "<unnamed>")
    _LOGGER.warning(
        "ble_midi '%s': The 'ble_midi' external component is deprecated and provided only as a "
        "drop-in transition wrapper for ESPHome core's 'ble_midi'. Migrate to 'midi_ble' "
        "(with 'type: client'), which is a superset of 'ble_midi' (note: 'midi_ble' uses "
        "1-16 MIDI channels instead of 0-15, 'sysex_max_length' instead of 'max_sysex_size', "
        "and 'control'/'data' instead of 'control_number'/'payload').",
        port_label,
    )
    if CONF_SYSEX_BUFFER_ID in config:
        _LOGGER.warning(
            "ble_midi '%s': 'sysex_buffer_id' is ignored by this compatibility wrapper "
            "(midi_ble manages its own SysEx buffers internally).",
            port_label,
        )
    return config


CONFIG_SCHEMA = cv.All(
    cv.only_on(list(midi_ble.BLE_CLIENT_BACKENDS)),
    cv.Schema(
        {
            cv.GenerateID(): cv.declare_id(BLEMidi),
            cv.GenerateID(midi_ble.CONF_BLE_ID): cv.use_id(esp32_ble.ESP32BLE),
            cv.Optional(CONF_SYSEX_BUFFER_ID): cv.validate_id_name,
            cv.Optional(CONF_MAX_SYSEX_SIZE, default=256): cv.int_range(
                min=8, max=2048
            ),
            cv.Optional(CONF_PAIR, default=False): cv.boolean,
            **{
                cv.Optional(key): (
                    automation.validate_synchronous_automation(
                        f"ble_midi {key}", "data"
                    )
                    if key in _BYTES_TRIGGERS
                    else automation.validate_automation({})
                )
                for key in _ALL_TRIGGER_KEYS
            },
        }
    )
    .extend(cv.COMPONENT_SCHEMA)
    .extend(ble_client.BLE_CLIENT_SCHEMA),
    _warn_deprecated,
)


def _final_validate(config: ConfigType) -> ConfigType:
    fconf = fv.full_config.get()
    midi_ble.validate_unique_ble_client_ids(fconf)
    return midi.final_validate_midi_port(config)


FINAL_VALIDATE_SCHEMA = _final_validate


async def to_code(config: ConfigType) -> None:
    cg.add_define("USE_MIDI_BLE_CLIENT")
    var = cg.new_Pvariable(config[CONF_ID])
    await cg.register_component(var, config)
    await ble_client.register_ble_node(var, config)
    ble_var = await cg.get_variable(config[midi_ble.CONF_BLE_ID])
    esp32_ble.register_ble_status_event_handler(ble_var, var)

    sysex_max = config[CONF_MAX_SYSEX_SIZE]
    tx_bytes = midi_ble.resolve_tx_buffer_bytes(sysex_max, tx_enabled=True)
    cg.add(var.set_port_id(config[CONF_ID].id))
    cg.add(var.set_sysex_max_length(sysex_max))
    cg.add(var.set_pair(config[CONF_PAIR]))
    cg.add(var.set_tx_buffer_bytes(tx_bytes))
    cg.add(var.set_max_packets_per_loop(midi_ble.DEFAULT_MAX_PACKETS_PER_LOOP))

    await automation.build_callback_automations(var, config, _CALLBACK_AUTOMATIONS)

    for conf in config.get(CONF_ON_MESSAGE, []):
        auto = await automation.new_automation(_BYTES_ARGS, conf)
        target = automation.parent_ref(auto)
        callback = cg.RawExpression(
            "[](const esphome::midi::MidiMessage &esphome__msg) {\n"
            "  if (esphome__msg.is_sysex()) {\n"
            "    if (esphome__msg.sysex_truncated || esphome__msg.sysex_data == nullptr || "
            "esphome__msg.sysex_length < 2)\n"
            "      return;\n"
            f"    {target}->trigger("
            "esphome::midi::ByteSpan(esphome__msg.sysex_data, esphome__msg.sysex_length));\n"
            "  } else {\n"
            "    uint8_t esphome__raw[3];\n"
            "    const size_t esphome__len = esphome::midi::MidiEncoder::encode("
            "esphome__msg, esphome__raw, sizeof(esphome__raw));\n"
            "    if (esphome__len > 0)\n"
            f"      {target}->trigger("
            "esphome::midi::ByteSpan(esphome__raw, esphome__len));\n"
            "  }\n"
            "}"
        )
        cg.add(var.add_on_message_callback(callback))


def _action_schema(keys: dict) -> cv.Schema:
    return cv.Schema(
        {
            cv.GenerateID(): cv.use_id(BLEMidi),
            **keys,
            cv.Optional(CONF_CHANNEL, default=0): cv.templatable(midi_channel),
        }
    )


_NOTE_ACTION_SCHEMA = _action_schema(
    {
        cv.Required(CONF_NOTE): cv.templatable(midi_data_byte),
        cv.Optional(CONF_VELOCITY, default=64): cv.templatable(midi_data_byte),
    }
)


async def _eval_int32(value, args) -> str:
    if isinstance(value, Lambda):
        lam = await cg.process_lambda(value, args, return_type=cg.int32)
        return str(automation.immediate_lambda_call(lam))
    return str(cg.safe_exp(value))


def _register_channel_action(
    name: str,
    schema: cv.Schema,
    factory: str,
    fields: tuple[tuple[str, int, int], ...],
) -> None:
    @automation.register_action(name, automation.ApplyAction, schema, synchronous=True)
    async def _to_code(config, action_id, template_arg, args):
        parent = automation.parent_ref(await cg.get_variable(config[CONF_ID]))
        ch_expr = await _eval_int32(config[CONF_CHANNEL], args)
        val_exprs = [await _eval_int32(config[key], args) for key, _, _ in fields]

        # Wrap in a block scope without bare `return` so ESPHome's inline action collector
        # can safely merge adjacent actions into one function.
        statements = [
            "{",
            f"  const int32_t esphome__ch = {ch_expr};",
            *(
                f"  const int32_t esphome__v{i} = {expr};"
                for i, expr in enumerate(val_exprs)
            ),
            "  if (esphome__ch < 0 || esphome__ch > 15) {",
            f'    {parent}->drop_out_of_range_tx("{name}", "channel", esphome__ch);',
        ]
        for i, (key, lo, hi) in enumerate(fields):
            statements.extend(
                [
                    f"  }} else if (esphome__v{i} < {lo} || esphome__v{i} > {hi}) {{",
                    f'    {parent}->drop_out_of_range_tx("{name}", "{key}", esphome__v{i});',
                ]
            )
        call_args = ", ".join(
            ["esphome__ch + 1", *(f"esphome__v{i}" for i in range(len(fields)))]
        )
        statements.extend(
            [
                "  } else {",
                f"    {parent}->send(esphome::midi::MidiMessage::{factory}({call_args}));",
                "  }",
                "}",
            ]
        )
        return automation.apply_statements_action(action_id, template_arg, args, statements)


_register_channel_action(
    "ble_midi.send_note_on",
    _NOTE_ACTION_SCHEMA,
    "note_on",
    ((CONF_NOTE, 0, 127), (CONF_VELOCITY, 0, 127)),
)
_register_channel_action(
    "ble_midi.send_note_off",
    _NOTE_ACTION_SCHEMA,
    "note_off",
    ((CONF_NOTE, 0, 127), (CONF_VELOCITY, 0, 127)),
)
_register_channel_action(
    "ble_midi.send_control_change",
    _action_schema(
        {
            cv.Required(CONF_CONTROL_NUMBER): cv.templatable(midi_data_byte),
            cv.Required(CONF_VALUE): cv.templatable(midi_data_byte),
        }
    ),
    "control_change",
    ((CONF_CONTROL_NUMBER, 0, 127), (CONF_VALUE, 0, 127)),
)
_register_channel_action(
    "ble_midi.send_program_change",
    _action_schema({cv.Required(CONF_PROGRAM): cv.templatable(midi_data_byte)}),
    "program_change",
    ((CONF_PROGRAM, 0, 127),),
)
_register_channel_action(
    "ble_midi.send_pitch_bend",
    _action_schema(
        {
            cv.Required(CONF_VALUE): cv.templatable(cv.int_range(min=-8192, max=8191)),
        }
    ),
    "pitch_bend",
    ((CONF_VALUE, -8192, 8191),),
)


def _bytes_action_schema(key: str) -> cv.Schema:
    return cv.Schema(
        {
            cv.GenerateID(): cv.use_id(BLEMidi),
            cv.Required(key): cv.templatable(cv.ensure_list(cv.hex_uint8_t)),
        }
    )


automation.register_apply_action(
    "ble_midi.send_sysex",
    _bytes_action_schema(CONF_PAYLOAD),
    automation.ApplyBytes(CONF_PAYLOAD, "send_sysex({})"),
)

automation.register_apply_action(
    "ble_midi.send_raw",
    _bytes_action_schema(CONF_DATA),
    automation.ApplyBytes(CONF_DATA, "send_bytes({})"),
)

automation.register_apply_condition(
    "ble_midi.connected",
    cv.Schema({cv.GenerateID(): cv.use_id(BLEMidi)}),
    "is_connected()",
)
