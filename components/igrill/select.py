import esphome.codegen as cg
import esphome.config_validation as cv
from esphome.components import select

from esphome.const import ENTITY_CATEGORY_CONFIG

from . import igrill_ns, IGrill

CONF_IGRILL_ID = "igrill_id"
CONF_TEMPERATURE_UNIT = "temperature_unit"

# These must match CELCIUS_UNIT_STRING and FAHRENHEIT_UNIT_STRING in igrill.h.
UNIT_OPTIONS = ["°C", "°F"]

IGrillTemperatureUnitSelect = igrill_ns.class_("IGrillTemperatureUnitSelect", select.Select, cg.Component)

CONFIG_SCHEMA = cv.Schema(
    {
        cv.GenerateID(CONF_IGRILL_ID): cv.use_id(IGrill),
        cv.Optional(CONF_TEMPERATURE_UNIT): select.select_schema(
            IGrillTemperatureUnitSelect,
            entity_category=ENTITY_CATEGORY_CONFIG,
            icon="mdi:thermometer",
        ),
    }
)


async def to_code(config):
    parent = await cg.get_variable(config[CONF_IGRILL_ID])

    if CONF_TEMPERATURE_UNIT in config:
        conf = config[CONF_TEMPERATURE_UNIT]
        sel = await select.new_select(conf, options=UNIT_OPTIONS)
        await cg.register_component(sel, conf)
        cg.add(parent.set_temperature_unit_select(sel))
