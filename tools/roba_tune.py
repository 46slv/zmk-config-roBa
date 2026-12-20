#!/usr/bin/env python3
"""roBa live scroll/pointer tuning CLI over the roBa USB Raw HID interface.

Self-contained MIT implementation with no third-party dependencies: the
Windows transport uses only the Python standard library and ctypes bindings to
setupapi.dll, hid.dll and kernel32.dll.  The HID device is matched strictly by
VID 0x1D50, PID 0x615E, Usage Page 0xFF60 and Usage 0x61 so the keyboard/mouse
collection (HID_0) and the RoBaStatus collection (Usage 0x01 / HID_1) are
never touched.

SET applies settings to RAM only; SAVE writes NVS explicitly.
"""

from __future__ import annotations

import argparse
import ctypes
import json
import os
import struct
import sys
import time
from dataclasses import dataclass
from typing import Dict, Iterable, List, Optional, Sequence, Tuple

# ---------------------------------------------------------------------------
# Protocol constants
# ---------------------------------------------------------------------------

VENDOR_ID = 0x1D50
PRODUCT_ID = 0x615E
USAGE_PAGE = 0xFF60
USAGE = 0x61

REPORT_SIZE = 32
PROTOCOL_VERSION = 1
ABI_VERSION = 2
HEADER_SIZE = 3
PAYLOAD_SIZE = REPORT_SIZE - HEADER_SIZE
MAX_SET_FIELDS = 5
READ_TIMEOUT_MS = 2000
# SAVE / RESET touch NVS through BLE-synced flash writes and may take a few
# seconds on the device; 10 s leaves ample headroom over a 2 s command.
SAVE_TIMEOUT_MS = 10000

STATUS_OK = 0
STATUS_BAD_VERSION = 1
STATUS_UNKNOWN_CMD = 2
STATUS_INVALID_ARG = 3
STATUS_NO_DEVICE = 4
STATUS_NOT_SUPPORTED = 5
STATUS_IO_ERROR = 6

STATUS_NAMES = {
    STATUS_OK: "OK",
    STATUS_BAD_VERSION: "BAD_VERSION",
    STATUS_UNKNOWN_CMD: "UNKNOWN_CMD",
    STATUS_INVALID_ARG: "INVALID_ARG",
    STATUS_NO_DEVICE: "NO_DEVICE",
    STATUS_NOT_SUPPORTED: "NOT_SUPPORTED",
    STATUS_IO_ERROR: "IO_ERROR",
}

CMD_GET_STATUS = 0x01
CMD_GET_FIELD = 0x02
CMD_SET_FIELDS = 0x03
CMD_SAVE = 0x04
CMD_REVERT = 0x05
CMD_RESET = 0x06

FLAG_HAS_SAVED = 0x01
FLAG_DIRTY = 0x02
FLAG_SETTINGS_SUPPORTED = 0x04

# Field IDs match zmk/roba_scroll_runtime.h and the Devicetree property names.
FIELD_DEFS: Tuple[Tuple[int, str], ...] = (
    (1, "scale"),
    (2, "scale-div"),
    (3, "active-low-speed-threshold"),
    (4, "active-low-speed-boost"),
    (5, "active-low-speed-eager"),
    (6, "gain"),
    (7, "blend"),
    (8, "start"),
    (9, "move"),
    (10, "min-events"),
    (11, "decel-samples"),
    (12, "decel-ratio"),
    (13, "release"),
    (14, "fast"),
    (15, "slow"),
    (16, "decay-fast"),
    (17, "decay-slow"),
    (18, "decay-tail"),
    (19, "friction"),
    (20, "stop"),
    (21, "peak-decay"),
    (22, "axis-mode"),
    (23, "snap-vertical-sector-deg"),
    (24, "snap-angle-offset-deg"),
    (25, "snap-lock-ms"),
    (26, "snap-idle-ms"),
    # roba_pointer runtime fields (ids 27..35, ABI v2)
    (27, "ptr-scale-x"),
    (28, "ptr-scale-y"),
    (29, "ptr-rotation-deg"),
    (30, "ptr-min-factor"),
    (31, "ptr-max-factor"),
    (32, "ptr-speed-threshold"),
    (33, "ptr-speed-max"),
    (34, "ptr-accel-exp"),
    (35, "ptr-smooth"),
)

FIELD_NAME_TO_ID: Dict[str, int] = {name: fid for fid, name in FIELD_DEFS}
FIELD_ID_TO_NAME: Dict[int, str] = {fid: name for fid, name in FIELD_DEFS}
FIELD_IDS: Tuple[int, ...] = tuple(fid for fid, _ in FIELD_DEFS)
FIELD_COUNT = len(FIELD_DEFS)

PRESETS: Dict[str, Tuple[Tuple[str, int], ...]] = {
    "trackpad-b": (
        ("start", 12),
        ("decel-samples", 3),
        ("fast", 0),
        ("slow", 0),
        ("decay-fast", 988),
        ("decay-slow", 988),
        ("decay-tail", 988),
        ("friction", 260),
        ("stop", 3),
    ),
    "trackpad-c": (
        ("start", 12),
        ("decel-samples", 3),
        ("fast", 0),
        ("slow", 0),
        ("decay-fast", 990),
        ("decay-slow", 990),
        ("decay-tail", 990),
        ("friction", 320),
        ("stop", 3),
    ),
    "trackpad-e": (
        ("start", 12),
        ("decel-samples", 3),
        ("fast", 45),
        ("slow", 18),
        ("decay-fast", 990),
        ("decay-slow", 982),
        ("decay-tail", 955),
        ("friction", 160),
        ("stop", 3),
    ),
    "inertia-985": (
        ("start", 12),
        ("decel-samples", 3),
        ("fast", 0),
        ("slow", 0),
        ("decay-fast", 985),
        ("decay-slow", 985),
        ("decay-tail", 985),
        ("friction", 14),
        ("stop", 3),
    ),
    "no-coast": (
        ("start", 20),
        ("decel-samples", 0),
        ("fast", 0),
        ("slow", 0),
        ("decay-fast", 980),
        ("decay-slow", 980),
        ("decay-tail", 980),
        ("friction", 14),
        ("stop", 3),
    ),
    # roba_pointer presets (ids 27..35)
    "ptr-balanced": (
        ("ptr-scale-x", 100),
        ("ptr-scale-y", 100),
        ("ptr-rotation-deg", 0),
        ("ptr-min-factor", 1000),
        ("ptr-max-factor", 3500),
        ("ptr-speed-threshold", 350),
        ("ptr-speed-max", 2800),
        ("ptr-accel-exp", 2),
        ("ptr-smooth", 0),
    ),
    "ptr-precise": (
        ("ptr-scale-x", 80),
        ("ptr-scale-y", 80),
        ("ptr-rotation-deg", 0),
        ("ptr-min-factor", 750),
        ("ptr-max-factor", 3000),
        ("ptr-speed-threshold", 400),
        ("ptr-speed-max", 3000),
        ("ptr-accel-exp", 2),
        ("ptr-smooth", 0),
    ),
    "ptr-fast": (
        ("ptr-scale-x", 130),
        ("ptr-scale-y", 130),
        ("ptr-rotation-deg", 0),
        ("ptr-min-factor", 1100),
        ("ptr-max-factor", 4500),
        ("ptr-speed-threshold", 300),
        ("ptr-speed-max", 2400),
        ("ptr-accel-exp", 2),
        ("ptr-smooth", 0),
    ),
    "ptr-linear": (
        ("ptr-scale-x", 100),
        ("ptr-scale-y", 100),
        ("ptr-rotation-deg", 0),
        ("ptr-min-factor", 1000),
        ("ptr-max-factor", 3500),
        ("ptr-speed-threshold", 300),
        ("ptr-speed-max", 3000),
        ("ptr-accel-exp", 1),
        ("ptr-smooth", 0),
    ),
    "ptr-rot30": (("ptr-rotation-deg", 30),),
    "ptr-rot-30": (("ptr-rotation-deg", -30),),
    "ptr-rot0": (("ptr-rotation-deg", 0),),
}


# ---------------------------------------------------------------------------
# Errors and data types
# ---------------------------------------------------------------------------


class TuneError(Exception):
    """Base class for user-facing tuning errors."""


class TuneTransportError(TuneError):
    """USB/HID transport failure."""


class TuneTimeoutError(TuneTransportError):
    """Timed out waiting for a HID response."""


class TuneProtocolError(TuneError):
    """Malformed or mismatched protocol frame."""


class TuneStatusError(TuneError):
    """Device returned a non-OK protocol status."""

    def __init__(self, status: int, command: Optional[int] = None, detail: str = ""):
        self.status = status
        self.command = command
        self.status_name = STATUS_NAMES.get(status, f"UNKNOWN({status})")
        message = f"device returned {self.status_name} (status={status})"
        if command is not None:
            message += f" for command 0x{command:02x}"
        if detail:
            message += f": {detail}"
        super().__init__(message)


@dataclass(frozen=True)
class Response:
    version: int
    seq: int
    status: int
    payload: bytes
    raw: bytes


@dataclass(frozen=True)
class TuneStatus:
    abi_version: int
    field_count: int
    flags: int
    has_saved: bool
    dirty: bool
    settings_supported: bool


@dataclass(frozen=True)
class FieldInfo:
    field_id: int
    name: str
    min_val: int
    max_val: int
    current: int
    default_val: int
    saved_val: int


# ---------------------------------------------------------------------------
# Protocol encoding / decoding
# ---------------------------------------------------------------------------


def encode_request(seq: int, cmd: int, payload: bytes = b"") -> bytes:
    if len(payload) > PAYLOAD_SIZE:
        raise ValueError(f"payload too large: {len(payload)} > {PAYLOAD_SIZE}")
    frame = bytearray(REPORT_SIZE)
    frame[0] = PROTOCOL_VERSION
    frame[1] = seq & 0xFF
    frame[2] = cmd & 0xFF
    frame[3 : 3 + len(payload)] = payload
    return bytes(frame)


def decode_response(frame: bytes) -> Response:
    if len(frame) != REPORT_SIZE:
        raise TuneProtocolError(
            f"response frame must be {REPORT_SIZE} bytes, got {len(frame)}"
        )
    frame = bytes(frame)
    return Response(
        version=frame[0],
        seq=frame[1],
        status=frame[2],
        payload=frame[HEADER_SIZE:],
        raw=frame,
    )


def decode_status(payload: bytes) -> TuneStatus:
    if len(payload) < 3:
        raise TuneProtocolError(f"GET_STATUS payload too short: {len(payload)}")
    abi_version, field_count, flags = payload[0], payload[1], payload[2]
    return TuneStatus(
        abi_version=abi_version,
        field_count=field_count,
        flags=flags,
        has_saved=bool(flags & FLAG_HAS_SAVED),
        dirty=bool(flags & FLAG_DIRTY),
        settings_supported=bool(flags & FLAG_SETTINGS_SUPPORTED),
    )


def decode_field_info(payload: bytes) -> FieldInfo:
    if len(payload) < 21:
        raise TuneProtocolError(f"GET_FIELD payload too short: {len(payload)}")
    field_id, min_val, max_val, current, default_val, saved_val = struct.unpack_from(
        "<Biiiii", payload, 0
    )
    return FieldInfo(
        field_id=field_id,
        name=FIELD_ID_TO_NAME.get(field_id, f"field-{field_id}"),
        min_val=min_val,
        max_val=max_val,
        current=current,
        default_val=default_val,
        saved_val=saved_val,
    )


def encode_set_fields_payload(pairs: Sequence[Tuple[int, int]]) -> bytes:
    if not 1 <= len(pairs) <= MAX_SET_FIELDS:
        raise ValueError(
            f"SET_FIELDS accepts 1..{MAX_SET_FIELDS} pairs, got {len(pairs)}"
        )
    out = bytearray([len(pairs)])
    for field_id, value in pairs:
        out += struct.pack("<Bi", field_id, int(value))
    return bytes(out)


def flags_dict(flags: int) -> Dict[str, bool]:
    return {
        "has_saved": bool(flags & FLAG_HAS_SAVED),
        "dirty": bool(flags & FLAG_DIRTY),
        "settings_supported": bool(flags & FLAG_SETTINGS_SUPPORTED),
    }


def flags_text(flags: int) -> str:
    d = flags_dict(flags)
    return (
        f"flags=0x{flags:02x} has_saved={str(d['has_saved']).lower()} "
        f"dirty={str(d['dirty']).lower()} "
        f"settings_supported={str(d['settings_supported']).lower()}"
    )


def resolve_field(field: object) -> int:
    if isinstance(field, int) and not isinstance(field, bool):
        if field in FIELD_ID_TO_NAME:
            return field
        raise TuneError(f"unknown field id: {field}")
    text = str(field).strip()
    if text in FIELD_NAME_TO_ID:
        return FIELD_NAME_TO_ID[text]
    if text.isdigit() and int(text) in FIELD_ID_TO_NAME:
        return int(text)
    raise TuneError(f"unknown field: {field}")


def resolve_pairs(pairs: Iterable[Tuple[object, object]]) -> List[Tuple[int, int]]:
    resolved: List[Tuple[int, int]] = []
    for field, value in pairs:
        if isinstance(value, bool):
            raise TuneError(f"invalid value for {field}: {value!r}")
        try:
            int_value = int(value)
        except (TypeError, ValueError) as exc:
            raise TuneError(f"invalid value for {field}: {value!r}") from exc
        resolved.append((resolve_field(field), int_value))
    return resolved


def parse_assignment(text: str) -> Tuple[str, int]:
    if "=" not in text:
        raise TuneError(f"expected field=value, got: {text}")
    name, raw_value = text.split("=", 1)
    name = name.strip()
    if not name:
        raise TuneError(f"missing field name in: {text}")
    resolve_field(name)
    try:
        value = int(raw_value.strip(), 0)
    except ValueError as exc:
        raise TuneError(f"invalid integer value in: {text}") from exc
    return name, value


def format_dts_value(value: int) -> str:
    if value < 0:
        return f"(-{abs(value)})"
    return str(value)


# ---------------------------------------------------------------------------
# Protocol client
# ---------------------------------------------------------------------------


class TuneClient:
    """Synchronous request/response client over a framed transport."""

    def __init__(
        self,
        transport: object,
        default_timeout_ms: int = READ_TIMEOUT_MS,
        slow_timeout_ms: int = SAVE_TIMEOUT_MS,
    ) -> None:
        self.transport = transport
        self.default_timeout_ms = default_timeout_ms
        self.slow_timeout_ms = slow_timeout_ms
        self._seq = 0

    def _next_seq(self) -> int:
        self._seq = (self._seq + 1) & 0xFF
        return self._seq

    def request(
        self, cmd: int, payload: bytes = b"", timeout_ms: Optional[int] = None
    ) -> bytes:
        seq = self._next_seq()
        frame = encode_request(seq, cmd, payload)
        if timeout_ms is None:
            timeout_ms = self.default_timeout_ms
        try:
            raw = self.transport.transact(frame, timeout_ms=timeout_ms)  # type: ignore[attr-defined]
        except TuneError:
            raise
        except Exception as exc:  # pragma: no cover - defensive wrapper
            raise TuneTransportError(f"transport failure: {exc}") from exc
        response = decode_response(raw)
        if response.version != PROTOCOL_VERSION:
            raise TuneProtocolError(
                f"protocol version mismatch: expected {PROTOCOL_VERSION}, "
                f"device returned {response.version}"
            )
        if response.seq != seq:
            raise TuneProtocolError(
                f"sequence mismatch: expected {seq}, got {response.seq}"
            )
        if response.status != STATUS_OK:
            raise TuneStatusError(response.status, cmd)
        return response.payload

    def get_status(self) -> TuneStatus:
        return decode_status(self.request(CMD_GET_STATUS))

    def get_field(self, field: object) -> FieldInfo:
        field_id = resolve_field(field)
        payload = self.request(CMD_GET_FIELD, bytes([field_id]))
        info = decode_field_info(payload)
        if info.field_id != field_id:
            raise TuneProtocolError(
                f"GET_FIELD returned id {info.field_id}, expected {field_id}"
            )
        return info

    def set_fields(self, pairs: Sequence[Tuple[object, object]]) -> List[int]:
        resolved = resolve_pairs(pairs)
        if not resolved:
            raise TuneError("no fields specified")
        results: List[int] = []
        for start in range(0, len(resolved), MAX_SET_FIELDS):
            chunk = resolved[start : start + MAX_SET_FIELDS]
            payload = self.request(CMD_SET_FIELDS, encode_set_fields_payload(chunk))
            if len(payload) < 2:
                raise TuneProtocolError(
                    f"SET_FIELDS response payload too short: {len(payload)}"
                )
            applied = payload[0]
            flags = payload[1]
            if applied != len(chunk):
                raise TuneProtocolError(
                    f"SET_FIELDS applied {applied} fields, expected {len(chunk)}"
                )
            results.append(flags)
        return results

    def _request_flags(self, cmd: int, timeout_ms: Optional[int] = None) -> int:
        payload = self.request(cmd, timeout_ms=timeout_ms)
        if len(payload) < 1:
            raise TuneProtocolError(f"command 0x{cmd:02x} response missing flags byte")
        return payload[0]

    def save(self) -> int:
        return self._request_flags(CMD_SAVE, timeout_ms=self.slow_timeout_ms)

    def revert(self) -> int:
        return self._request_flags(CMD_REVERT)

    def reset(self) -> int:
        return self._request_flags(CMD_RESET, timeout_ms=self.slow_timeout_ms)

    def dump(self) -> Tuple[TuneStatus, List[FieldInfo]]:
        status = self.get_status()
        infos = [self.get_field(field_id) for field_id in FIELD_IDS]
        return status, infos


# ---------------------------------------------------------------------------
# Windows Win32 HID transport (zero third-party dependencies)
# ---------------------------------------------------------------------------

_DIGCF_PRESENT = 0x00000002
_DIGCF_DEVICEINTERFACE = 0x00000010
_ERROR_NO_MORE_ITEMS = 259
_ERROR_IO_PENDING = 997
_ERROR_OPERATION_ABORTED = 995
_WAIT_OBJECT_0 = 0
_WAIT_TIMEOUT = 258
_GENERIC_READ = 0x80000000
_GENERIC_WRITE = 0x40000000
_FILE_SHARE_READ = 0x00000001
_FILE_SHARE_WRITE = 0x00000002
_OPEN_EXISTING = 3
_FILE_FLAG_OVERLAPPED = 0x40000000
_HIDP_STATUS_SUCCESS = 0x00110000
_INVALID_HANDLE_VALUE = ctypes.c_void_p(-1).value


class _GUID(ctypes.Structure):
    _fields_ = [
        ("Data1", ctypes.c_uint32),
        ("Data2", ctypes.c_uint16),
        ("Data3", ctypes.c_uint16),
        ("Data4", ctypes.c_ubyte * 8),
    ]


class _SP_DEVICE_INTERFACE_DATA(ctypes.Structure):
    _fields_ = [
        ("cbSize", ctypes.c_uint32),
        ("InterfaceClassGuid", _GUID),
        ("Flags", ctypes.c_uint32),
        ("Reserved", ctypes.c_void_p),
    ]


class _HIDD_ATTRIBUTES(ctypes.Structure):
    _fields_ = [
        ("Size", ctypes.c_uint32),
        ("VendorID", ctypes.c_uint16),
        ("ProductID", ctypes.c_uint16),
        ("VersionNumber", ctypes.c_uint16),
    ]


class _HIDP_CAPS(ctypes.Structure):
    _fields_ = [
        ("Usage", ctypes.c_uint16),
        ("UsagePage", ctypes.c_uint16),
        ("InputReportByteLength", ctypes.c_uint16),
        ("OutputReportByteLength", ctypes.c_uint16),
        ("FeatureReportByteLength", ctypes.c_uint16),
        ("Reserved", ctypes.c_uint16 * 17),
        ("NumberLinkCollectionNodes", ctypes.c_uint16),
        ("NumberInputButtonCaps", ctypes.c_uint16),
        ("NumberInputValueCaps", ctypes.c_uint16),
        ("NumberInputDataIndices", ctypes.c_uint16),
        ("NumberOutputButtonCaps", ctypes.c_uint16),
        ("NumberOutputValueCaps", ctypes.c_uint16),
        ("NumberOutputDataIndices", ctypes.c_uint16),
        ("NumberFeatureButtonCaps", ctypes.c_uint16),
        ("NumberFeatureValueCaps", ctypes.c_uint16),
        ("NumberFeatureDataIndices", ctypes.c_uint16),
    ]


class _OVERLAPPED(ctypes.Structure):
    _fields_ = [
        ("Internal", ctypes.c_void_p),
        ("InternalHigh", ctypes.c_void_p),
        ("Offset", ctypes.c_uint32),
        ("OffsetHigh", ctypes.c_uint32),
        ("hEvent", ctypes.c_void_p),
    ]


class _Win32HidApi:
    """Thin ctypes wrapper around setupapi/hid/kernel32."""

    def __init__(self) -> None:
        if os.name != "nt":
            raise TuneTransportError("the Win32 HID transport requires Windows")
        self.kernel32 = ctypes.WinDLL("kernel32.dll", use_last_error=True)
        self.setupapi = ctypes.WinDLL("setupapi.dll", use_last_error=True)
        self.hid = ctypes.WinDLL("hid.dll", use_last_error=True)
        self._bind()

    def _bind(self) -> None:
        k = self.kernel32
        s = self.setupapi
        h = self.hid

        h.HidD_GetHidGuid.argtypes = [ctypes.POINTER(_GUID)]
        h.HidD_GetHidGuid.restype = None
        h.HidD_GetAttributes.argtypes = [
            ctypes.c_void_p,
            ctypes.POINTER(_HIDD_ATTRIBUTES),
        ]
        h.HidD_GetAttributes.restype = ctypes.c_ubyte
        h.HidD_GetPreparsedData.argtypes = [
            ctypes.c_void_p,
            ctypes.POINTER(ctypes.c_void_p),
        ]
        h.HidD_GetPreparsedData.restype = ctypes.c_ubyte
        h.HidD_FreePreparsedData.argtypes = [ctypes.c_void_p]
        h.HidD_FreePreparsedData.restype = ctypes.c_ubyte
        h.HidP_GetCaps.argtypes = [
            ctypes.c_void_p,
            ctypes.POINTER(_HIDP_CAPS),
        ]
        h.HidP_GetCaps.restype = ctypes.c_long

        s.SetupDiGetClassDevsW.argtypes = [
            ctypes.POINTER(_GUID),
            ctypes.c_wchar_p,
            ctypes.c_void_p,
            ctypes.c_uint32,
        ]
        s.SetupDiGetClassDevsW.restype = ctypes.c_void_p
        s.SetupDiEnumDeviceInterfaces.argtypes = [
            ctypes.c_void_p,
            ctypes.c_void_p,
            ctypes.POINTER(_GUID),
            ctypes.c_uint32,
            ctypes.POINTER(_SP_DEVICE_INTERFACE_DATA),
        ]
        s.SetupDiEnumDeviceInterfaces.restype = ctypes.c_int
        s.SetupDiGetDeviceInterfaceDetailW.argtypes = [
            ctypes.c_void_p,
            ctypes.POINTER(_SP_DEVICE_INTERFACE_DATA),
            ctypes.c_void_p,
            ctypes.c_uint32,
            ctypes.POINTER(ctypes.c_uint32),
            ctypes.c_void_p,
        ]
        s.SetupDiGetDeviceInterfaceDetailW.restype = ctypes.c_int
        s.SetupDiDestroyDeviceInfoList.argtypes = [ctypes.c_void_p]
        s.SetupDiDestroyDeviceInfoList.restype = ctypes.c_int

        k.CreateFileW.argtypes = [
            ctypes.c_wchar_p,
            ctypes.c_uint32,
            ctypes.c_uint32,
            ctypes.c_void_p,
            ctypes.c_uint32,
            ctypes.c_uint32,
            ctypes.c_void_p,
        ]
        k.CreateFileW.restype = ctypes.c_void_p
        k.CloseHandle.argtypes = [ctypes.c_void_p]
        k.CloseHandle.restype = ctypes.c_int
        k.CreateEventW.argtypes = [
            ctypes.c_void_p,
            ctypes.c_int,
            ctypes.c_int,
            ctypes.c_wchar_p,
        ]
        k.CreateEventW.restype = ctypes.c_void_p
        k.ResetEvent.argtypes = [ctypes.c_void_p]
        k.ResetEvent.restype = ctypes.c_int
        k.WaitForSingleObject.argtypes = [ctypes.c_void_p, ctypes.c_uint32]
        k.WaitForSingleObject.restype = ctypes.c_uint32
        k.GetOverlappedResult.argtypes = [
            ctypes.c_void_p,
            ctypes.POINTER(_OVERLAPPED),
            ctypes.POINTER(ctypes.c_uint32),
            ctypes.c_int,
        ]
        k.GetOverlappedResult.restype = ctypes.c_int
        k.CancelIoEx.argtypes = [
            ctypes.c_void_p,
            ctypes.POINTER(_OVERLAPPED),
        ]
        k.CancelIoEx.restype = ctypes.c_int
        for fn in (k.WriteFile, k.ReadFile):
            fn.argtypes = [
                ctypes.c_void_p,
                ctypes.c_void_p,
                ctypes.c_uint32,
                ctypes.POINTER(ctypes.c_uint32),
                ctypes.POINTER(_OVERLAPPED),
            ]
            fn.restype = ctypes.c_int

    def device_paths(self) -> Iterable[str]:
        guid = _GUID()
        self.hid.HidD_GetHidGuid(ctypes.byref(guid))
        info_set = self.setupapi.SetupDiGetClassDevsW(
            ctypes.byref(guid),
            None,
            None,
            _DIGCF_PRESENT | _DIGCF_DEVICEINTERFACE,
        )
        if not info_set or info_set == _INVALID_HANDLE_VALUE:
            raise TuneTransportError(
                f"SetupDiGetClassDevs failed (Win32 error {ctypes.get_last_error()})"
            )
        try:
            index = 0
            while True:
                iface = _SP_DEVICE_INTERFACE_DATA()
                iface.cbSize = ctypes.sizeof(_SP_DEVICE_INTERFACE_DATA)
                ok = self.setupapi.SetupDiEnumDeviceInterfaces(
                    info_set,
                    None,
                    ctypes.byref(guid),
                    index,
                    ctypes.byref(iface),
                )
                if not ok:
                    err = ctypes.get_last_error()
                    if err == _ERROR_NO_MORE_ITEMS:
                        break
                    raise TuneTransportError(
                        f"SetupDiEnumDeviceInterfaces failed (Win32 error {err})"
                    )
                index += 1
                required = ctypes.c_uint32(0)
                self.setupapi.SetupDiGetDeviceInterfaceDetailW(
                    info_set,
                    ctypes.byref(iface),
                    None,
                    0,
                    ctypes.byref(required),
                    None,
                )
                if required.value <= 0:
                    continue
                detail = ctypes.create_string_buffer(required.value)
                cb_size = 8 if ctypes.sizeof(ctypes.c_void_p) == 8 else 6
                ctypes.cast(detail, ctypes.POINTER(ctypes.c_uint32))[0] = cb_size
                if not self.setupapi.SetupDiGetDeviceInterfaceDetailW(
                    info_set,
                    ctypes.byref(iface),
                    detail,
                    required.value,
                    ctypes.byref(required),
                    None,
                ):
                    continue
                yield ctypes.wstring_at(
                    ctypes.addressof(detail) + ctypes.sizeof(ctypes.c_uint32)
                )
        finally:
            self.setupapi.SetupDiDestroyDeviceInfoList(info_set)

    def query_caps(self, path: str) -> Optional[Tuple[int, int]]:
        handle = self.kernel32.CreateFileW(
            path,
            0,
            _FILE_SHARE_READ | _FILE_SHARE_WRITE,
            None,
            _OPEN_EXISTING,
            0,
            None,
        )
        if not handle or handle == _INVALID_HANDLE_VALUE:
            return None
        try:
            attrs = _HIDD_ATTRIBUTES()
            attrs.Size = ctypes.sizeof(_HIDD_ATTRIBUTES)
            if not self.hid.HidD_GetAttributes(handle, ctypes.byref(attrs)):
                return None
            if attrs.VendorID != VENDOR_ID or attrs.ProductID != PRODUCT_ID:
                return None
            preparsed = ctypes.c_void_p()
            if not self.hid.HidD_GetPreparsedData(handle, ctypes.byref(preparsed)):
                return None
            try:
                caps = _HIDP_CAPS()
                if (
                    self.hid.HidP_GetCaps(preparsed, ctypes.byref(caps))
                    != _HIDP_STATUS_SUCCESS
                ):
                    return None
                if caps.UsagePage != USAGE_PAGE or caps.Usage != USAGE:
                    return None
                if caps.InputReportByteLength not in (REPORT_SIZE, REPORT_SIZE + 1):
                    return None
                if caps.OutputReportByteLength not in (REPORT_SIZE, REPORT_SIZE + 1):
                    return None
                return (
                    int(caps.InputReportByteLength),
                    int(caps.OutputReportByteLength),
                )
            finally:
                self.hid.HidD_FreePreparsedData(preparsed)
        finally:
            self.kernel32.CloseHandle(handle)

    def open_rw(self, path: str) -> Optional[int]:
        handle = self.kernel32.CreateFileW(
            path,
            _GENERIC_READ | _GENERIC_WRITE,
            _FILE_SHARE_READ | _FILE_SHARE_WRITE,
            None,
            _OPEN_EXISTING,
            _FILE_FLAG_OVERLAPPED,
            None,
        )
        if not handle or handle == _INVALID_HANDLE_VALUE:
            return None
        return handle


class WindowsHidTransport:
    """Single-handle overlapped HID transport for the roBa tuning TLC."""

    def __init__(
        self,
        api: _Win32HidApi,
        path: str,
        handle: int,
        input_report_length: int,
        output_report_length: int,
    ) -> None:
        self._api = api
        self.path = path
        self._handle = handle
        self._input_report_length = max(input_report_length, REPORT_SIZE)
        self._output_report_length = max(output_report_length, REPORT_SIZE + 1)
        self._event = api.kernel32.CreateEventW(None, 0, 0, None)
        if not self._event:
            api.kernel32.CloseHandle(handle)
            raise TuneTransportError(
                f"CreateEvent failed (Win32 error {ctypes.get_last_error()})"
            )
        self._closed = False

    @classmethod
    def open(cls) -> "WindowsHidTransport":
        api = _Win32HidApi()
        candidates = []
        for path in api.device_paths():
            lower = path.lower()
            if "vid_1d50" not in lower or "pid_615e" not in lower:
                continue
            caps = api.query_caps(path)
            if caps is not None:
                candidates.append((path, caps))
        for path, (input_len, output_len) in candidates:
            handle = api.open_rw(path)
            if handle is not None:
                return cls(api, path, handle, input_len, output_len)
        if not candidates:
            raise TuneTransportError(
                "roBa tuning HID interface not found "
                "(VID 0x1D50, PID 0x615E, Usage Page 0xFF60, Usage 0x61); "
                "connect roBa_R over USB with CONFIG_ROBA_TUNE_HID=y"
            )
        raise TuneTransportError(
            "roBa tuning HID interface found but could not be opened read/write"
        )

    def close(self) -> None:
        if self._closed:
            return
        self._closed = True
        if self._handle:
            self._api.kernel32.CancelIoEx(self._handle, None)
            self._api.kernel32.CloseHandle(self._handle)
            self._handle = 0
        if self._event:
            self._api.kernel32.CloseHandle(self._event)
            self._event = 0

    def __enter__(self) -> "WindowsHidTransport":
        return self

    def __exit__(self, exc_type, exc, tb) -> None:
        self.close()

    def _overlapped_io(self, func, buf, length: int, timeout_ms: int, label: str) -> int:
        ov = _OVERLAPPED()
        ov.hEvent = self._event
        self._api.kernel32.ResetEvent(self._event)
        bytes_done = ctypes.c_uint32(0)
        buf_ptr = ctypes.cast(buf, ctypes.c_void_p)
        ok = func(
            self._handle,
            buf_ptr,
            length,
            ctypes.byref(bytes_done),
            ctypes.byref(ov),
        )
        if not ok:
            err = ctypes.get_last_error()
            if err != _ERROR_IO_PENDING:
                raise TuneTransportError(f"{label} failed (Win32 error {err})")
            wait_rc = self._api.kernel32.WaitForSingleObject(self._event, int(timeout_ms))
            if wait_rc == _WAIT_TIMEOUT:
                self._api.kernel32.CancelIoEx(self._handle, ctypes.byref(ov))
                # Reap the canceled request before locals leave scope.
                self._api.kernel32.GetOverlappedResult(
                    self._handle, ctypes.byref(ov), ctypes.byref(bytes_done), 1
                )
                raise TuneTimeoutError(
                    f"{label} timed out after {int(timeout_ms)} ms"
                )
            if wait_rc != _WAIT_OBJECT_0:
                raise TuneTransportError(
                    f"{label} wait failed (wait result {wait_rc})"
                )
        result = ctypes.c_uint32(0)
        if not self._api.kernel32.GetOverlappedResult(
            self._handle, ctypes.byref(ov), ctypes.byref(result), 0
        ):
            err = ctypes.get_last_error()
            if err == _ERROR_OPERATION_ABORTED:
                raise TuneTimeoutError(f"{label} aborted after timeout")
            raise TuneTransportError(f"{label} completion failed (Win32 error {err})")
        return int(result.value)

    def _write_frame(self, request: bytes, timeout_ms: int = READ_TIMEOUT_MS) -> None:
        # Windows requires a leading Report ID byte even when the descriptor
        # does not declare Report IDs: 0x00 + 32-byte payload = 33 bytes.
        payload = b"\x00" + bytes(request)
        buf = ctypes.create_string_buffer(payload, len(payload))
        written = self._overlapped_io(
            self._api.kernel32.WriteFile,
            buf,
            len(payload),
            timeout_ms,
            "WriteFile",
        )
        if written != len(payload):
            raise TuneTransportError(
                f"WriteFile wrote {written} bytes, expected {len(payload)}"
            )

    def _read_frame(self, timeout_ms: int) -> bytes:
        buf = ctypes.create_string_buffer(self._input_report_length)
        read = self._overlapped_io(
            self._api.kernel32.ReadFile,
            buf,
            self._input_report_length,
            max(1, int(timeout_ms)),
            "ReadFile",
        )
        data = buf.raw[:read]
        if read == REPORT_SIZE + 1 and data[0] == 0x00:
            return data[1:]
        if read == REPORT_SIZE:
            return data
        raise TuneProtocolError(
            f"unexpected input report length {read} (report ID byte {data[:1].hex()})"
        )

    def transact(self, request: bytes, timeout_ms: int = READ_TIMEOUT_MS) -> bytes:
        if self._closed:
            raise TuneTransportError("transport is closed")
        if len(request) != REPORT_SIZE:
            raise TuneProtocolError(
                f"request frame must be {REPORT_SIZE} bytes, got {len(request)}"
            )
        timeout_ms = max(1, int(timeout_ms))
        self._write_frame(request, timeout_ms)
        deadline = time.monotonic() + timeout_ms / 1000.0
        while True:
            remaining_ms = int((deadline - time.monotonic()) * 1000.0)
            if remaining_ms <= 0:
                raise TuneTimeoutError(
                    f"timed out after {timeout_ms} ms waiting for response"
                )
            frame = self._read_frame(remaining_ms)
            # Ignore stale/unsolicited frames whose sequence byte does not match.
            if frame[1] == request[1]:
                return frame


# ---------------------------------------------------------------------------
# CLI commands
# ---------------------------------------------------------------------------


def cmd_status(client: TuneClient, args: argparse.Namespace) -> int:
    status = client.get_status()
    print(f"protocol: {PROTOCOL_VERSION}")
    print(f"abi_version: {status.abi_version}")
    print(f"field_count: {status.field_count}")
    print(f"has_saved: {str(status.has_saved).lower()}")
    print(f"dirty: {str(status.dirty).lower()}")
    print(f"settings_supported: {str(status.settings_supported).lower()}")
    print(f"flags: 0x{status.flags:02x}")
    return 0


def cmd_dump(client: TuneClient, args: argparse.Namespace) -> int:
    status, infos = client.dump()
    if args.json:
        payload = {
            "protocol_version": PROTOCOL_VERSION,
            "status": {
                "abi_version": status.abi_version,
                "field_count": status.field_count,
                "flags": status.flags,
                "has_saved": status.has_saved,
                "dirty": status.dirty,
                "settings_supported": status.settings_supported,
            },
            "fields": [
                {
                    "id": info.field_id,
                    "name": info.name,
                    "min": info.min_val,
                    "max": info.max_val,
                    "current": info.current,
                    "default": info.default_val,
                    "saved": info.saved_val,
                }
                for info in infos
            ],
        }
        print(json.dumps(payload, indent=2))
        return 0

    print(
        f"protocol={PROTOCOL_VERSION} abi={status.abi_version} "
        f"fields={status.field_count} {flags_text(status.flags)}"
    )
    header = f"{'ID':>2}  {'FIELD':<27} {'CURRENT':>8} {'MIN':>6} {'MAX':>6} {'DEFAULT':>8} {'SAVED':>8}"
    print(header)
    print("-" * len(header))
    for info in infos:
        print(
            f"{info.field_id:>2}  {info.name:<27} {info.current:>8} "
            f"{info.min_val:>6} {info.max_val:>6} {info.default_val:>8} "
            f"{info.saved_val:>8}"
        )
    return 0


def cmd_get(client: TuneClient, args: argparse.Namespace) -> int:
    field_ids = [resolve_field(field) for field in args.fields]
    for field_id in field_ids:
        info = client.get_field(field_id)
        print(f"{info.name} = {info.current}")
    return 0


def _apply_and_report(
    client: TuneClient, pairs: Sequence[Tuple[object, object]], save: bool
) -> int:
    resolved = resolve_pairs(pairs)
    flags_per_batch = client.set_fields(resolved)
    batches = len(flags_per_batch)
    print(f"applied {len(resolved)} field(s) in {batches} batch(es)")
    for field_id, value in resolved:
        print(f"  {FIELD_ID_TO_NAME[field_id]} = {value}")
    if flags_per_batch:
        print(f"status: {flags_text(flags_per_batch[-1])}")
    if save:
        flags = client.save()
        print(f"saved: {flags_text(flags)}")
    return 0


def cmd_set(client: TuneClient, args: argparse.Namespace) -> int:
    pairs = [parse_assignment(text) for text in args.assignments]
    return _apply_and_report(client, pairs, args.save)


def list_presets() -> None:
    for name, pairs in PRESETS.items():
        values = ", ".join(f"{field}={value}" for field, value in pairs)
        print(f"{name}: {values}")


def cmd_preset(client: Optional[TuneClient], args: argparse.Namespace) -> int:
    if args.list:
        list_presets()
        return 0
    if not args.name:
        raise TuneError("preset name is required (use 'preset --list')")
    if args.name not in PRESETS:
        raise TuneError(
            f"unknown preset: {args.name} (available: {', '.join(PRESETS)})"
        )
    assert client is not None
    pairs = PRESETS[args.name]
    print(f"preset {args.name}:")
    return _apply_and_report(client, pairs, args.save)


def cmd_save(client: TuneClient, args: argparse.Namespace) -> int:
    flags = client.save()
    print(f"saved: {flags_text(flags)}")
    return 0


def cmd_revert(client: TuneClient, args: argparse.Namespace) -> int:
    flags = client.revert()
    print(f"reverted: {flags_text(flags)}")
    return 0


def cmd_reset(client: TuneClient, args: argparse.Namespace) -> int:
    flags = client.reset()
    print(f"reset: {flags_text(flags)}")
    return 0


def format_export_dts(infos: Sequence[FieldInfo]) -> str:
    scroll_infos = [info for info in infos if roba_tune_is_scroll_name(info.name)]
    pointer_infos = [info for info in infos if not roba_tune_is_scroll_name(info.name)]
    lines = [
        "/* roBa runtime configuration export (protocol v1, ABI v2).",
        " * Paste these properties into the roba_scroll and roba_pointer nodes in roBa.dtsi.",
        " */",
        "&roba_scroll {",
    ]
    for info in scroll_infos:
        lines.append(f"        {info.name} = <{format_dts_value(info.current)}>;")
    lines.append("};")
    lines.append("")
    lines.append("&roba_pointer {")
    for info in pointer_infos:
        name = info.name[4:] if info.name.startswith("ptr-") else info.name
        lines.append(f"        {name} = <{format_dts_value(info.current)}>;")
    lines.append("};")
    return "\n".join(lines)


def roba_tune_is_scroll_name(name: str) -> bool:
    return (not name.startswith("ptr-")) and name in FIELD_NAME_TO_ID and FIELD_NAME_TO_ID[name] <= 26


def cmd_export_dts(client: TuneClient, args: argparse.Namespace) -> int:
    _, infos = client.dump()
    print(format_export_dts(infos))
    return 0


def _positive_timeout(value: str) -> int:
    try:
        parsed = int(value)
    except ValueError as exc:
        raise argparse.ArgumentTypeError(f"invalid timeout: {value}") from exc
    if parsed < 1:
        raise argparse.ArgumentTypeError("timeout must be at least 1 ms")
    return parsed


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        prog="roba_tune.py",
        description=(
            "Live tune roBa scroll and pointer settings over USB Raw HID "
            "(VID 0x1D50, PID 0x615E, Usage Page 0xFF60, Usage 0x61)."
        ),
    )
    parser.add_argument(
        "--timeout-ms",
        dest="global_timeout_ms",
        type=_positive_timeout,
        default=None,
        help="Override the response timeout for this command (default 2000 ms; save/reset 10000 ms)",
    )
    sub = parser.add_subparsers(dest="command", required=True)

    def add_timeout(sp: argparse.ArgumentParser) -> None:
        sp.add_argument(
            "--timeout-ms",
            dest="timeout_ms",
            type=_positive_timeout,
            default=None,
            help="Override the response timeout in milliseconds",
        )

    p = sub.add_parser("status", help="Show runtime configuration status flags")
    add_timeout(p)
    p.set_defaults(func=cmd_status)

    p = sub.add_parser("dump", help="Show all 35 runtime fields")
    p.add_argument("--json", action="store_true", help="Emit JSON")
    add_timeout(p)
    p.set_defaults(func=cmd_dump)

    p = sub.add_parser("get", help="Read one or more fields")
    p.add_argument("fields", nargs="+", metavar="FIELD")
    add_timeout(p)
    p.set_defaults(func=cmd_get)

    p = sub.add_parser(
        "set",
        help="Set fields in RAM (sent in automatic batches of up to 5)",
    )
    p.add_argument("assignments", nargs="+", metavar="FIELD=VALUE")
    p.add_argument("--save", action="store_true", help="Also save to NVS after applying")
    add_timeout(p)
    p.set_defaults(func=cmd_set)

    p = sub.add_parser("preset", help="Apply a named scroll or pointer preset")
    p.add_argument("name", nargs="?", help="Preset name")
    p.add_argument("--list", action="store_true", help="List available presets")
    p.add_argument("--save", action="store_true", help="Also save to NVS after applying")
    add_timeout(p)
    p.set_defaults(func=cmd_preset)

    p = sub.add_parser("save", help="Persist current RAM settings to NVS (10 s timeout)")
    add_timeout(p)
    p.set_defaults(func=cmd_save)

    p = sub.add_parser("revert", help="Restore saved baseline (or DT defaults)")
    add_timeout(p)
    p.set_defaults(func=cmd_revert)

    p = sub.add_parser(
        "reset", help="Delete saved settings and restore DT defaults (10 s timeout)"
    )
    add_timeout(p)
    p.set_defaults(func=cmd_reset)

    p = sub.add_parser(
        "export-dts",
        help="Print current device values in roBa.dtsi paste format",
    )
    add_timeout(p)
    p.set_defaults(func=cmd_export_dts)

    return parser


def main(argv: Optional[Sequence[str]] = None, *, transport: object = None) -> int:
    parser = build_parser()
    args = parser.parse_args(argv)

    if args.command == "preset" and args.list:
        list_presets()
        return 0

    timeout_override = getattr(args, "timeout_ms", None)
    if timeout_override is None:
        timeout_override = getattr(args, "global_timeout_ms", None)
    default_timeout = timeout_override if timeout_override is not None else READ_TIMEOUT_MS
    slow_timeout = timeout_override if timeout_override is not None else SAVE_TIMEOUT_MS

    own_transport = transport is None
    active = transport
    try:
        if own_transport:
            active = WindowsHidTransport.open()
        client = TuneClient(  # type: ignore[arg-type]
            active,
            default_timeout_ms=int(default_timeout),
            slow_timeout_ms=int(slow_timeout),
        )
        return int(args.func(client, args))
    except TuneError as exc:
        print(f"roba_tune: error: {exc}", file=sys.stderr)
        return 1
    finally:
        if own_transport and active is not None:
            close = getattr(active, "close", None)
            if callable(close):
                close()


if __name__ == "__main__":
    raise SystemExit(main())
