"""The board template, which says what every value means.

A board names its LIVE keys as it likes. The template maps each key to a
column with a property URI, a unit, a sensor and the rules that make a value
valid. Look a value up by property, never by key or column name.
"""
from __future__ import annotations

from collections.abc import Mapping
from dataclasses import dataclass
import hashlib
import json
import math
from types import MappingProxyType
from typing import Any

from .wire import IntegrityError

Number = int | float


def refuse_constant(value: str) -> None:
    raise ValueError(f"{value} is not JSON")


def parse_object(data: bytes, what: str) -> Mapping[str, Any]:
    """One UTF-8 JSON object. NaN and Infinity are not JSON and are refused."""
    try:
        value = json.loads(data.decode("utf-8"), parse_constant=refuse_constant)
    except (ValueError, RecursionError):
        raise IntegrityError(f"{what} is not valid UTF-8 JSON") from None
    if not isinstance(value, dict):
        raise IntegrityError(f"{what} is a JSON {type(value).__name__}, not an object")
    return MappingProxyType(value)


def is_number(value: object) -> bool:
    """A finite number. A whole number too large for a float is not one."""
    if not isinstance(value, (int, float)) or isinstance(value, bool):
        return False
    try:
        return math.isfinite(value)
    except OverflowError:
        return False


@dataclass(frozen=True)
class Field:
    """One column. An optional part the template does not state is None."""

    column: str
    live_key: str | None
    property: str | None
    title: str
    unit: str | None
    sensor: str | None
    raw: Mapping[str, Any]


@dataclass(frozen=True)
class Reading:
    """One value and whether it can be used.

    `value` is None unless `state` is "ok". The other states are
    "absent"   this board sends no such key,
    "null"     the board has no usable value now,
    "invalid"  the sensor status says the value does not count,
    "range"    outside the range the sensor can measure,
    "unknown"  the template has a rule that cannot be checked from LIVE.
    """

    field: Field
    value: Number | None
    state: str


def _optional_text(column: Mapping[str, Any], key: str) -> str | None:
    value = column.get(key)
    return value if isinstance(value, str) else None


class Template:
    """The exact template bytes of a board, parsed. `sha256` is their hash."""

    def __init__(self, data: bytes) -> None:
        self.data = data
        self.sha256 = hashlib.sha256(data).hexdigest()
        self.raw = parse_object(data, "template")
        try:
            live_keys = self.raw["firmware"]["live_keys"]
            columns = [column for asset in self.raw["item_assets"].values()
                       for column in asset.get("table:columns", [])]
            self.fields = tuple(self._field(column, live_keys) for column in columns)
        except (KeyError, TypeError, AttributeError):
            raise IntegrityError("template has no usable columns or LIVE keys") from None
        self._keys = {field.column: field.live_key for field in self.fields}

    @staticmethod
    def _field(column: Mapping[str, Any], live_keys: Mapping[str, Any]) -> Field:
        name = column["name"]
        if not isinstance(name, str):
            raise TypeError("a column name is text")
        return Field(column=name, live_key=_optional_text(live_keys, name),
                     property=_optional_text(column, "opensensor:property"),
                     title=_optional_text(column, "title") or name.replace("_", " "),
                     unit=_optional_text(column, "unit"),
                     sensor=_optional_text(column, "opensensor:procedure"),
                     raw=MappingProxyType(column))

    def __repr__(self) -> str:
        return f"Template(fields={len(self.fields)}, sha256={self.sha256!r})"

    def find(self, property_uri: str) -> tuple[Field, ...]:
        """Every column of one property. A board with two sensors has two."""
        return tuple(field for field in self.fields if field.property == property_uri)

    def readings(self, live: Mapping[str, Any], property_uri: str) -> tuple[Reading, ...]:
        """The LIVE readings of one property. Columns that are only in files are left out."""
        return tuple(self.read(live, field) for field in self.find(property_uri) if field.live_key)

    def read(self, live: Mapping[str, Any], field: Field) -> Reading:
        """One value after the checks its column asks for."""
        if field.live_key is None or field.live_key not in live:
            return Reading(field, None, "absent")
        value = live[field.live_key]
        if value is None:
            return Reading(field, None, "null")
        if not is_number(value):
            return Reading(field, None, "invalid")
        state = self._gate(live, field.raw.get("opensensor:valid_when"))
        if state == "ok":
            state = self._range(value, field.raw.get("opensensor:plausible_range"))
        return Reading(field, value if state == "ok" else None, state)

    def _gate(self, live: Mapping[str, Any], rule: object) -> str:
        if rule is None:
            return "ok"
        if not isinstance(rule, Mapping) or len(rule) != 2:
            return "unknown"
        key = self._keys.get(str(rule.get("column")))
        if key is None or key not in live:
            return "unknown"
        if "equals" in rule:
            return "ok" if live[key] is not None and live[key] == rule["equals"] else "invalid"
        if rule.get("finite") is True:
            return "ok" if is_number(live[key]) else "invalid"
        return "unknown"

    @staticmethod
    def _range(value: Number, limits: object) -> str:
        if limits is None:
            return "ok"
        if not isinstance(limits, list) or len(limits) != 2 or not all(map(is_number, limits)):
            return "unknown"
        return "ok" if limits[0] <= value <= limits[1] else "range"
