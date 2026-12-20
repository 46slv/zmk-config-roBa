"""Offline tests for tools/roba_tune.py (no USB access)."""

from __future__ import annotations

import contextlib
import io
import json
import struct
import sys
import unittest
from pathlib import Path

TOOLS_DIR = Path(__file__).resolve().parents[2] / "tools"
sys.path.insert(0, str(TOOLS_DIR))

import roba_tune as rt  # noqa: E402

# Independent copy of the runtime field table used by the tests (ABI v2:
# scroll ids 1..26 with owner-accepted golden scroll defaults, pointer
# ids 27..35).
EXPECTED_FIELDS = (
    (1, "scale", 1, 1000, 22),
    (2, "scale-div", 1, 1000, 60),
    (3, "active-low-speed-threshold", 0, 500, 20),
    (4, "active-low-speed-boost", 0, 1000, 0),
    (5, "active-low-speed-eager", 0, 1000, 500),
    (6, "gain", 0, 1000, 800),
    (7, "blend", 0, 1000, 200),
    (8, "start", 1, 500, 6),
    (9, "move", 0, 1000, 6),
    (10, "min-events", 1, 20, 3),
    (11, "decel-samples", 0, 20, 3),
    (12, "decel-ratio", 100, 999, 820),
    (13, "release", 4, 500, 16),
    (14, "fast", 0, 500, 0),
    (15, "slow", 0, 500, 0),
    (16, "decay-fast", 1, 999, 992),
    (17, "decay-slow", 1, 999, 992),
    (18, "decay-tail", 1, 999, 992),
    (19, "friction", 0, 5000, 55),
    (20, "stop", 0, 200, 1),
    (21, "peak-decay", 1, 1000, 990),
    (22, "axis-mode", 0, 1, 0),
    (23, "snap-vertical-sector-deg", 1, 179, 120),
    (24, "snap-angle-offset-deg", -180, 180, 30),
    (25, "snap-lock-ms", 0, 2000, 175),
    (26, "snap-idle-ms", 0, 2000, 175),
    (27, "ptr-scale-x", 10, 400, 100),
    (28, "ptr-scale-y", 10, 400, 100),
    (29, "ptr-rotation-deg", -180, 180, 0),
    (30, "ptr-min-factor", 200, 2000, 1000),
    (31, "ptr-max-factor", 1000, 8000, 3500),
    (32, "ptr-speed-threshold", 50, 3000, 350),
    (33, "ptr-speed-max", 200, 10000, 2800),
    (34, "ptr-accel-exp", 1, 3, 2),
    (35, "ptr-smooth", 0, 900, 0),
)

EXPECTED_DEFAULTS = {name: default for _fid, name, _mn, _mx, default in EXPECTED_FIELDS}

EXPECTED_PRESETS = {
    "trackpad-b": {
        "start": 12,
        "decel-samples": 3,
        "fast": 0,
        "slow": 0,
        "decay-fast": 988,
        "decay-slow": 988,
        "decay-tail": 988,
        "friction": 260,
        "stop": 3,
    },
    "trackpad-c": {
        "start": 12,
        "decel-samples": 3,
        "fast": 0,
        "slow": 0,
        "decay-fast": 990,
        "decay-slow": 990,
        "decay-tail": 990,
        "friction": 320,
        "stop": 3,
    },
    "trackpad-e": {
        "start": 12,
        "decel-samples": 3,
        "fast": 45,
        "slow": 18,
        "decay-fast": 990,
        "decay-slow": 982,
        "decay-tail": 955,
        "friction": 160,
        "stop": 3,
    },
    "inertia-985": {
        "start": 12,
        "decel-samples": 3,
        "fast": 0,
        "slow": 0,
        "decay-fast": 985,
        "decay-slow": 985,
        "decay-tail": 985,
        "friction": 14,
        "stop": 3,
    },
    "no-coast": {
        "start": 20,
        "decel-samples": 0,
        "fast": 0,
        "slow": 0,
        "decay-fast": 980,
        "decay-slow": 980,
        "decay-tail": 980,
        "friction": 14,
        "stop": 3,
    },
    "ptr-balanced": {
        "ptr-scale-x": 100,
        "ptr-scale-y": 100,
        "ptr-rotation-deg": 0,
        "ptr-min-factor": 1000,
        "ptr-max-factor": 3500,
        "ptr-speed-threshold": 350,
        "ptr-speed-max": 2800,
        "ptr-accel-exp": 2,
        "ptr-smooth": 0,
    },
    "ptr-precise": {
        "ptr-scale-x": 80,
        "ptr-scale-y": 80,
        "ptr-rotation-deg": 0,
        "ptr-min-factor": 750,
        "ptr-max-factor": 3000,
        "ptr-speed-threshold": 400,
        "ptr-speed-max": 3000,
        "ptr-accel-exp": 2,
        "ptr-smooth": 0,
    },
    "ptr-fast": {
        "ptr-scale-x": 130,
        "ptr-scale-y": 130,
        "ptr-rotation-deg": 0,
        "ptr-min-factor": 1100,
        "ptr-max-factor": 4500,
        "ptr-speed-threshold": 300,
        "ptr-speed-max": 2400,
        "ptr-accel-exp": 2,
        "ptr-smooth": 0,
    },
    "ptr-linear": {
        "ptr-scale-x": 100,
        "ptr-scale-y": 100,
        "ptr-rotation-deg": 0,
        "ptr-min-factor": 1000,
        "ptr-max-factor": 3500,
        "ptr-speed-threshold": 300,
        "ptr-speed-max": 3000,
        "ptr-accel-exp": 1,
        "ptr-smooth": 0,
    },
    "ptr-rot30": {"ptr-rotation-deg": 30},
    "ptr-rot-30": {"ptr-rotation-deg": -30},
    "ptr-rot0": {"ptr-rotation-deg": 0},
}


class FakeFirmware:
    """In-memory model of the roBa tuning protocol and runtime semantics."""

    def __init__(self):
        self.fields = {
            fid: {"min": mn, "max": mx, "default": dflt, "current": dflt, "saved": dflt}
            for fid, _name, mn, mx, dflt in EXPECTED_FIELDS
        }
        self.has_saved = False
        self.settings_supported = True
        self.force_status = None
        self.reply_version = 1
        self.seq_override = None
        self.truncate_response = None
        self.error = None
        self.requests = []
        self.timeouts = []

    @property
    def commands(self):
        return [frame[2] for frame in self.requests]

    def _dirty(self):
        for field in self.fields.values():
            baseline = field["saved"] if self.has_saved else field["default"]
            if field["current"] != baseline:
                return True
        return False

    def _flags(self):
        flags = 0
        if self.has_saved:
            flags |= rt.FLAG_HAS_SAVED
        if self._dirty():
            flags |= rt.FLAG_DIRTY
        if self.settings_supported:
            flags |= rt.FLAG_SETTINGS_SUPPORTED
        return flags

    def _response(self, seq, status, payload=b""):
        frame = bytearray(rt.REPORT_SIZE)
        frame[0] = self.reply_version
        frame[1] = seq if self.seq_override is None else self.seq_override
        frame[2] = status
        frame[3 : 3 + len(payload)] = payload
        raw = bytes(frame)
        if self.truncate_response is not None:
            raw = raw[: self.truncate_response]
        return raw

    def transact(self, request, timeout_ms=rt.READ_TIMEOUT_MS):
        request = bytes(request)
        if len(request) != rt.REPORT_SIZE:
            raise AssertionError(f"request length {len(request)}")
        self.requests.append(request)
        self.timeouts.append(timeout_ms)
        if self.error is not None:
            error = self.error
            self.error = None
            raise error

        version, seq, cmd = request[0], request[1], request[2]
        payload = request[3:]

        if self.force_status is not None:
            return self._response(seq, self.force_status)
        if version != rt.PROTOCOL_VERSION:
            return self._response(seq, rt.STATUS_BAD_VERSION)

        if cmd == rt.CMD_GET_STATUS:
            return self._response(
                seq,
                rt.STATUS_OK,
                bytes([rt.ABI_VERSION, rt.FIELD_COUNT, self._flags()]),
            )
        if cmd == rt.CMD_GET_FIELD:
            fid = payload[0]
            if fid not in self.fields:
                return self._response(seq, rt.STATUS_INVALID_ARG)
            field = self.fields[fid]
            saved = field["saved"] if self.has_saved else field["default"]
            body = struct.pack(
                "<Biiiii",
                fid,
                field["min"],
                field["max"],
                field["current"],
                field["default"],
                saved,
            )
            return self._response(seq, rt.STATUS_OK, body)
        if cmd == rt.CMD_SET_FIELDS:
            count = payload[0]
            if count == 0 or count > rt.MAX_SET_FIELDS:
                return self._response(seq, rt.STATUS_INVALID_ARG)
            pairs = []
            for i in range(count):
                fid = payload[1 + i * 5]
                value = struct.unpack_from("<i", payload, 2 + i * 5)[0]
                if fid not in self.fields:
                    return self._response(seq, rt.STATUS_INVALID_ARG)
                field = self.fields[fid]
                if value < field["min"] or value > field["max"]:
                    return self._response(seq, rt.STATUS_INVALID_ARG)
                pairs.append((fid, value))
            for fid, value in pairs:
                self.fields[fid]["current"] = value
            return self._response(
                seq, rt.STATUS_OK, bytes([count, self._flags()])
            )
        if cmd == rt.CMD_SAVE:
            if not self.settings_supported:
                return self._response(seq, rt.STATUS_NOT_SUPPORTED)
            differs = any(
                field["current"] != field["default"]
                for field in self.fields.values()
            )
            for field in self.fields.values():
                field["saved"] = field["current"]
            if differs:
                self.has_saved = True
            else:
                self.has_saved = False
                for field in self.fields.values():
                    field["saved"] = field["default"]
            return self._response(seq, rt.STATUS_OK, bytes([self._flags()]))
        if cmd == rt.CMD_REVERT:
            for field in self.fields.values():
                field["current"] = (
                    field["saved"] if self.has_saved else field["default"]
                )
            return self._response(seq, rt.STATUS_OK, bytes([self._flags()]))
        if cmd == rt.CMD_RESET:
            for field in self.fields.values():
                field["current"] = field["default"]
                field["saved"] = field["default"]
            self.has_saved = False
            if not self.settings_supported:
                return self._response(seq, rt.STATUS_NOT_SUPPORTED)
            return self._response(seq, rt.STATUS_OK, bytes([self._flags()]))
        return self._response(seq, rt.STATUS_UNKNOWN_CMD)


def run_cli(argv, firmware=None, **kwargs):
    stdout = io.StringIO()
    stderr = io.StringIO()
    with contextlib.redirect_stdout(stdout), contextlib.redirect_stderr(stderr):
        code = rt.main(argv, transport=firmware, **kwargs)
    return code, stdout.getvalue(), stderr.getvalue()


class ProtocolEncodingTests(unittest.TestCase):
    def test_field_table_matches_spec(self):
        self.assertEqual(rt.ABI_VERSION, 2)
        self.assertEqual(rt.FIELD_COUNT, 35)
        self.assertEqual(len(rt.FIELD_DEFS), 35)
        self.assertEqual(rt.FIELD_IDS, tuple(range(1, 36)))
        expected_names = [entry[1] for entry in EXPECTED_FIELDS]
        self.assertEqual([name for _, name in rt.FIELD_DEFS], expected_names)
        for fid, name in rt.FIELD_DEFS:
            self.assertEqual(rt.resolve_field(name), fid)
            self.assertEqual(rt.resolve_field(str(fid)), fid)
            self.assertEqual(rt.resolve_field(fid), fid)
        with self.assertRaises(rt.TuneError):
            rt.resolve_field("does-not-exist")
        with self.assertRaises(rt.TuneError):
            rt.resolve_field(0)
        with self.assertRaises(rt.TuneError):
            rt.resolve_field(36)
        with self.assertRaises(rt.TuneError):
            rt.resolve_field("ptr-does-not-exist")

    def test_preset_table_matches_spec(self):
        self.assertEqual(set(rt.PRESETS), set(EXPECTED_PRESETS))
        for name, expected in EXPECTED_PRESETS.items():
            self.assertEqual(dict(rt.PRESETS[name]), expected, msg=name)
        self.assertEqual(
            dict(rt.PRESETS["ptr-rot30"]), {"ptr-rotation-deg": 30}
        )
        self.assertEqual(
            dict(rt.PRESETS["ptr-rot-30"]), {"ptr-rotation-deg": -30}
        )
        self.assertEqual(
            dict(rt.PRESETS["ptr-rot0"]), {"ptr-rotation-deg": 0}
        )
        self.assertEqual(dict(rt.PRESETS["ptr-linear"])["ptr-accel-exp"], 1)

    def test_encode_request_layout(self):
        payload = bytes([1, 16, 0xDC, 0x03, 0x00, 0x00])
        frame = rt.encode_request(0x12, rt.CMD_SET_FIELDS, payload)
        self.assertEqual(len(frame), 32)
        self.assertEqual(frame[0], rt.PROTOCOL_VERSION)
        self.assertEqual(frame[1], 0x12)
        self.assertEqual(frame[2], rt.CMD_SET_FIELDS)
        self.assertEqual(frame[3 : 3 + len(payload)], payload)
        self.assertEqual(frame[3 + len(payload) :], bytes(32 - 3 - len(payload)))
        with self.assertRaises(ValueError):
            rt.encode_request(1, 1, bytes(30))

    def test_decode_response_and_payloads(self):
        frame = bytearray(32)
        frame[0] = 1
        frame[1] = 9
        frame[2] = 0
        frame[3] = 2
        frame[4] = 35
        frame[5] = 0x07
        response = rt.decode_response(bytes(frame))
        self.assertEqual(response.version, 1)
        self.assertEqual(response.seq, 9)
        self.assertEqual(response.status, 0)
        status = rt.decode_status(response.payload)
        self.assertEqual(status.abi_version, 2)
        self.assertEqual(status.field_count, 35)
        self.assertEqual(status.flags, 0x07)
        self.assertTrue(status.has_saved)
        self.assertTrue(status.dirty)
        self.assertTrue(status.settings_supported)

        payload = struct.pack("<Biiiii", 24, -180, 180, -30, 30, 30)
        info = rt.decode_field_info(payload)
        self.assertEqual(info.field_id, 24)
        self.assertEqual(info.name, "snap-angle-offset-deg")
        self.assertEqual(
            (info.min_val, info.max_val, info.current, info.default_val, info.saved_val),
            (-180, 180, -30, 30, 30),
        )

        payload = struct.pack("<Biiiii", 29, -180, 180, -30, 0, 0)
        info = rt.decode_field_info(payload)
        self.assertEqual(info.field_id, 29)
        self.assertEqual(info.name, "ptr-rotation-deg")
        self.assertEqual(info.current, -30)
        self.assertEqual(info.default_val, 0)

        with self.assertRaises(rt.TuneProtocolError):
            rt.decode_response(bytes(31))
        with self.assertRaises(rt.TuneProtocolError):
            rt.decode_status(bytes(2))
        with self.assertRaises(rt.TuneProtocolError):
            rt.decode_field_info(bytes(20))

    def test_encode_set_fields_payload(self):
        for count in range(1, 6):
            pairs = [(fid, value) for fid, _, _, _, value in EXPECTED_FIELDS[:count]]
            payload = rt.encode_set_fields_payload(pairs)
            self.assertEqual(len(payload), 1 + 5 * count)
            self.assertEqual(payload[0], count)
            for i, (fid, value) in enumerate(pairs):
                self.assertEqual(payload[1 + i * 5], fid)
                self.assertEqual(
                    struct.unpack_from("<i", payload, 2 + i * 5)[0], value
                )
        # Pointer pairs encode exactly like scroll pairs.
        pairs = [(29, -30), (27, 250)]
        payload = rt.encode_set_fields_payload(pairs)
        self.assertEqual(payload[0], 2)
        self.assertEqual(payload[1], 29)
        self.assertEqual(struct.unpack_from("<i", payload, 2)[0], -30)
        self.assertEqual(payload[6], 27)
        self.assertEqual(struct.unpack_from("<i", payload, 7)[0], 250)
        with self.assertRaises(ValueError):
            rt.encode_set_fields_payload([])
        with self.assertRaises(ValueError):
            rt.encode_set_fields_payload([(1, 4)] * 6)

    def test_flags_helpers(self):
        self.assertEqual(
            rt.flags_dict(0x07),
            {"has_saved": True, "dirty": True, "settings_supported": True},
        )
        self.assertEqual(
            rt.flags_dict(0x04),
            {"has_saved": False, "dirty": False, "settings_supported": True},
        )
        text = rt.flags_text(0x05)
        self.assertIn("flags=0x05", text)
        self.assertIn("has_saved=true", text)
        self.assertIn("dirty=false", text)


class ClientTests(unittest.TestCase):
    def test_status_dump_get_and_request_padding(self):
        fw = FakeFirmware()
        client = rt.TuneClient(fw)
        status = client.get_status()
        self.assertEqual(status.abi_version, 2)
        self.assertEqual(status.field_count, 35)
        self.assertFalse(status.has_saved)
        self.assertFalse(status.dirty)
        self.assertTrue(status.settings_supported)
        self.assertEqual(fw.requests[-1][3:], bytes(29))
        self.assertEqual(fw.timeouts[-1], rt.READ_TIMEOUT_MS)

        info = client.get_field("decay-fast")
        self.assertEqual(info.field_id, 16)
        self.assertEqual(info.current, 992)
        self.assertEqual(info.default_val, 992)
        self.assertEqual(info.saved_val, 992)
        self.assertEqual(fw.requests[-1][3], 16)
        self.assertEqual(fw.requests[-1][4:], bytes(28))

        info = client.get_field("ptr-rotation-deg")
        self.assertEqual(info.field_id, 29)
        self.assertEqual(info.current, 0)
        self.assertEqual(fw.requests[-1][3], 29)

        _, infos = client.dump()
        self.assertEqual(len(infos), 35)
        self.assertEqual([item.field_id for item in infos], list(range(1, 36)))
        self.assertEqual(len(fw.requests), 1 + 1 + 1 + 1 + 35)
        for frame in fw.requests:
            self.assertEqual(len(frame), 32)
            self.assertEqual(frame[0], 1)

    def test_set_fields_splits_batches_at_five(self):
        fw = FakeFirmware()
        client = rt.TuneClient(fw)
        pairs = [
            ("scale", 5),
            ("scale-div", 50),
            ("start", 14),
            ("move", 22),
            ("min-events", 3),
            ("ptr-scale-x", 150),
            ("ptr-rotation-deg", -30),
        ]
        flags = client.set_fields(pairs)
        self.assertEqual(len(flags), 2)
        self.assertEqual(fw.commands, [rt.CMD_SET_FIELDS, rt.CMD_SET_FIELDS])
        self.assertEqual(fw.requests[0][3], 5)
        self.assertEqual(fw.requests[1][3], 2)
        self.assertNotIn(rt.CMD_SAVE, fw.commands)
        self.assertEqual(fw.fields[1]["current"], 5)
        self.assertEqual(fw.fields[2]["current"], 50)
        self.assertEqual(fw.fields[27]["current"], 150)
        self.assertEqual(fw.fields[29]["current"], -30)
        self.assertFalse(fw.has_saved)
        for frame in fw.requests:
            count = frame[3]
            self.assertEqual(frame[4 + 5 * count :], bytes(28 - 5 * count))

    def test_sequence_wraps(self):
        fw = FakeFirmware()
        client = rt.TuneClient(fw)
        self.assertEqual(client._next_seq(), 1)
        client._seq = 255
        self.assertEqual(client._next_seq(), 0)
        self.assertEqual(client._next_seq(), 1)
        client.get_status()
        self.assertEqual(fw.requests[-1][1], 2)

    def test_protocol_errors(self):
        fw = FakeFirmware()
        fw.reply_version = 2
        with self.assertRaises(rt.TuneProtocolError):
            rt.TuneClient(fw).get_status()

        fw = FakeFirmware()
        fw.seq_override = 0x99
        with self.assertRaises(rt.TuneProtocolError):
            rt.TuneClient(fw).get_status()

        fw = FakeFirmware()
        fw.truncate_response = 31
        with self.assertRaises(rt.TuneProtocolError):
            rt.TuneClient(fw).get_status()

        fw = FakeFirmware()
        fw.error = rt.TuneTimeoutError("read timed out")
        with self.assertRaises(rt.TuneTimeoutError):
            rt.TuneClient(fw).get_status()

        fw = FakeFirmware()
        fw.error = RuntimeError("boom")
        with self.assertRaises(rt.TuneTransportError):
            rt.TuneClient(fw).get_status()

    def test_status_errors(self):
        for status in range(1, 7):
            fw = FakeFirmware()
            fw.force_status = status
            with self.assertRaises(rt.TuneStatusError) as ctx:
                rt.TuneClient(fw).get_status()
            self.assertEqual(ctx.exception.status, status)
            self.assertEqual(ctx.exception.status_name, rt.STATUS_NAMES[status])
            code, out, err = run_cli(["status"], fw)
            self.assertEqual(code, 1)
            self.assertEqual(out, "")
            self.assertIn(rt.STATUS_NAMES[status], err)

    def test_set_fields_server_side_errors(self):
        fw = FakeFirmware()
        client = rt.TuneClient(fw)
        with self.assertRaises(rt.TuneError):
            client.set_fields([("bogus", 1)])
        self.assertEqual(fw.requests, [])
        with self.assertRaises(rt.TuneStatusError):
            client.set_fields([("decay-fast", 5000)])
        self.assertEqual(fw.fields[16]["current"], 992)
        with self.assertRaises(rt.TuneStatusError):
            client.set_fields([("decay-fast", 990), ("friction", 999999)])
        self.assertEqual(fw.fields[16]["current"], 992)
        self.assertEqual(fw.fields[19]["current"], 55)
        # Pointer range validation is atomic across a mixed batch.
        with self.assertRaises(rt.TuneStatusError):
            client.set_fields([("decay-fast", 990), ("ptr-scale-x", 999)])
        self.assertEqual(fw.fields[16]["current"], 992)
        self.assertEqual(fw.fields[27]["current"], 100)
        with self.assertRaises(rt.TuneStatusError):
            client.set_fields([("ptr-rotation-deg", 181)])
        self.assertEqual(fw.fields[29]["current"], 0)
        with self.assertRaises(rt.TuneStatusError):
            client.set_fields([("ptr-smooth", 901)])
        self.assertEqual(fw.fields[35]["current"], 0)

    def test_pointer_field_bounds(self):
        pointer_defs = [entry for entry in EXPECTED_FIELDS if entry[0] >= 27]
        self.assertEqual(len(pointer_defs), 9)
        fw = FakeFirmware()
        client = rt.TuneClient(fw)
        for fid, name, mn, mx, _default in pointer_defs:
            with self.subTest(field=name):
                self.assertEqual(client.set_fields([(name, mn)])[0] & 0x03, 0x02)
                self.assertEqual(fw.fields[fid]["current"], mn)
                self.assertEqual(client.get_field(name).current, mn)
                client.set_fields([(name, mx)])
                self.assertEqual(fw.fields[fid]["current"], mx)
                with self.assertRaises(rt.TuneStatusError):
                    client.set_fields([(name, mn - 1)])
                with self.assertRaises(rt.TuneStatusError):
                    client.set_fields([(name, mx + 1)])
                self.assertEqual(fw.fields[fid]["current"], mx)


class CliCommandTests(unittest.TestCase):
    def test_preset_each_preset_and_save(self):
        for name, expected in EXPECTED_PRESETS.items():
            with self.subTest(preset=name):
                expected_pairs = [(field, value) for field, value in expected.items()]
                count = len(expected_pairs)
                batches = (count + 4) // 5
                sizes = [
                    min(5, count - 5 * i) for i in range(batches)
                ]

                fw = FakeFirmware()
                code, out, err = run_cli(["preset", name], fw)
                self.assertEqual(code, 0, msg=err)
                self.assertEqual(err, "")
                self.assertIn(f"preset {name}:", out)
                self.assertIn(
                    f"applied {count} field(s) in {batches} batch(es)", out
                )
                self.assertEqual(
                    fw.commands, [rt.CMD_SET_FIELDS] * batches
                )
                self.assertNotIn(rt.CMD_SAVE, fw.commands)
                for field, value in expected_pairs:
                    fid = rt.FIELD_NAME_TO_ID[field]
                    self.assertEqual(fw.fields[fid]["current"], value, msg=field)
                for i, size in enumerate(sizes):
                    self.assertEqual(fw.requests[i][3], size)
                    self.assertEqual(
                        fw.requests[i][4 + 5 * size :], bytes(28 - 5 * size)
                    )
                self.assertFalse(fw.has_saved)

                fw = FakeFirmware()
                code, out, err = run_cli(["preset", name, "--save"], fw)
                self.assertEqual(code, 0, msg=err)
                self.assertEqual(
                    fw.commands,
                    [rt.CMD_SET_FIELDS] * batches + [rt.CMD_SAVE],
                )
                self.assertIn("saved:", out)
                for field, value in expected_pairs:
                    fid = rt.FIELD_NAME_TO_ID[field]
                    self.assertEqual(fw.fields[fid]["current"], value, msg=field)
                    self.assertEqual(fw.fields[fid]["saved"], value, msg=field)
                differs_from_defaults = any(
                    fw.fields[fid]["current"] != fw.fields[fid]["default"]
                    for fid in fw.fields
                )
                self.assertEqual(fw.has_saved, differs_from_defaults)
                self.assertEqual(fw.timeouts[-1], rt.SAVE_TIMEOUT_MS)

    def test_preset_list_does_not_touch_device(self):
        code, out, err = run_cli(["preset", "--list"])
        self.assertEqual(code, 0)
        self.assertEqual(err, "")
        for name in EXPECTED_PRESETS:
            self.assertIn(f"{name}:", out)
        for name in ("ptr-balanced", "ptr-precise", "ptr-fast", "ptr-linear",
                     "ptr-rot30", "ptr-rot-30", "ptr-rot0"):
            self.assertIn(name, out)

        fw = FakeFirmware()
        code, out, err = run_cli(["preset", "--list"], fw)
        self.assertEqual(code, 0)
        self.assertEqual(fw.requests, [])
        self.assertEqual(fw.timeouts, [])

    def test_set_multiple_batches_and_save(self):
        fw = FakeFirmware()
        assignments = [
            "start=14",
            "decel-samples=2",
            "fast=10",
            "slow=5",
            "decay-fast=990",
            "decay-slow=985",
            "decay-tail=970",
            "friction=200",
            "stop=4",
            "gain=510",
            "blend=490",
            "move=30",
        ]
        code, out, err = run_cli(["set", *assignments], fw)
        self.assertEqual(code, 0, msg=err)
        self.assertIn("applied 12 field(s) in 3 batch(es)", out)
        self.assertEqual(
            fw.commands,
            [rt.CMD_SET_FIELDS, rt.CMD_SET_FIELDS, rt.CMD_SET_FIELDS],
        )
        self.assertEqual([fw.requests[i][3] for i in range(3)], [5, 5, 2])
        self.assertEqual(fw.timeouts, [rt.READ_TIMEOUT_MS] * 3)
        expected = {
            "start": 14,
            "decel-samples": 2,
            "fast": 10,
            "slow": 5,
            "decay-fast": 990,
            "decay-slow": 985,
            "decay-tail": 970,
            "friction": 200,
            "stop": 4,
            "gain": 510,
            "blend": 490,
            "move": 30,
        }
        for field, value in expected.items():
            self.assertEqual(
                fw.fields[rt.FIELD_NAME_TO_ID[field]]["current"], value, msg=field
            )
        self.assertFalse(fw.has_saved)

        fw = FakeFirmware()
        code, out, err = run_cli(
            ["set", "decay-fast=990", "friction=300", "--save"], fw
        )
        self.assertEqual(code, 0, msg=err)
        self.assertEqual(fw.commands, [rt.CMD_SET_FIELDS, rt.CMD_SAVE])
        self.assertEqual(fw.timeouts, [rt.READ_TIMEOUT_MS, rt.SAVE_TIMEOUT_MS])
        self.assertEqual(fw.fields[16]["saved"], 990)
        self.assertEqual(fw.fields[19]["saved"], 300)
        self.assertTrue(fw.has_saved)
        self.assertIn("saved:", out)

    def test_pointer_fields_cli_and_persistence(self):
        values = {
            "ptr-scale-x": 150,
            "ptr-scale-y": 80,
            "ptr-rotation-deg": -30,
            "ptr-min-factor": 900,
            "ptr-max-factor": 4000,
            "ptr-speed-threshold": 500,
            "ptr-speed-max": 3500,
            "ptr-accel-exp": 3,
            "ptr-smooth": 250,
        }
        fw = FakeFirmware()
        assignments = [f"{name}={value}" for name, value in values.items()]
        code, out, err = run_cli(["set", *assignments], fw)
        self.assertEqual(code, 0, msg=err)
        self.assertIn("applied 9 field(s) in 2 batch(es)", out)
        self.assertEqual(fw.commands, [rt.CMD_SET_FIELDS, rt.CMD_SET_FIELDS])
        self.assertEqual([fw.requests[i][3] for i in range(2)], [5, 4])
        for name, value in values.items():
            fid = rt.FIELD_NAME_TO_ID[name]
            self.assertEqual(fw.fields[fid]["current"], value, msg=name)

        code, out, err = run_cli(["get", *values.keys()], fw)
        self.assertEqual(code, 0, msg=err)
        expected_out = "\n".join(
            f"{name} = {value}" for name, value in values.items()
        ) + "\n"
        self.assertEqual(out, expected_out)

        fw.timeouts.clear()
        code, out, err = run_cli(["save"], fw)
        self.assertEqual(code, 0, msg=err)
        self.assertEqual(fw.timeouts, [rt.SAVE_TIMEOUT_MS])
        for name, value in values.items():
            fid = rt.FIELD_NAME_TO_ID[name]
            self.assertEqual(fw.fields[fid]["saved"], value, msg=name)

        # Change a pointer field then revert restores the saved value.
        code, out, err = run_cli(
            ["set", "ptr-rotation-deg=45", "ptr-smooth=0"], fw
        )
        self.assertEqual(code, 0, msg=err)
        self.assertEqual(fw.fields[29]["current"], 45)
        self.assertEqual(fw.fields[35]["current"], 0)
        code, out, err = run_cli(["revert"], fw)
        self.assertEqual(code, 0, msg=err)
        self.assertEqual(fw.fields[29]["current"], -30)
        self.assertEqual(fw.fields[35]["current"], 250)

        fw.timeouts.clear()
        code, out, err = run_cli(["reset"], fw)
        self.assertEqual(code, 0, msg=err)
        self.assertEqual(fw.timeouts, [rt.SAVE_TIMEOUT_MS])
        for fid, _name, _mn, _mx, default in EXPECTED_FIELDS:
            self.assertEqual(fw.fields[fid]["current"], default)
        self.assertFalse(fw.has_saved)

    def test_set_validation_errors(self):
        fw = FakeFirmware()
        code, out, err = run_cli(["set", "not-a-field=1"], fw)
        self.assertEqual(code, 1)
        self.assertEqual(out, "")
        self.assertIn("unknown field", err)
        self.assertEqual(fw.requests, [])

        code, out, err = run_cli(["set", "ptr-bogus=1"], fw)
        self.assertEqual(code, 1)
        self.assertIn("unknown field", err)
        self.assertEqual(fw.requests, [])

        code, out, err = run_cli(["set", "decay-fast=notanint"], fw)
        self.assertEqual(code, 1)
        self.assertIn("invalid integer", err)
        self.assertEqual(fw.requests, [])

        code, out, err = run_cli(["set", "decay-fast"], fw)
        self.assertEqual(code, 1)
        self.assertIn("expected field=value", err)

        code, out, err = run_cli(["set", "ptr-scale-x=9"], fw)
        self.assertEqual(code, 1)
        self.assertIn("INVALID_ARG", err)
        self.assertEqual(fw.fields[27]["current"], 100)

    def test_status_dump_json_and_get(self):
        fw = FakeFirmware()
        code, out, err = run_cli(["status"], fw)
        self.assertEqual(code, 0, msg=err)
        self.assertIn("abi_version: 2", out)
        self.assertIn("field_count: 35", out)
        self.assertIn("has_saved: false", out)
        self.assertIn("settings_supported: true", out)

        fw = FakeFirmware()
        code, out, err = run_cli(["dump", "--json"], fw)
        self.assertEqual(code, 0, msg=err)
        data = json.loads(out)
        self.assertEqual(data["protocol_version"], 1)
        self.assertEqual(data["status"]["abi_version"], 2)
        self.assertEqual(data["status"]["field_count"], 35)
        self.assertFalse(data["status"]["dirty"])
        self.assertTrue(data["status"]["settings_supported"])
        self.assertEqual(len(data["fields"]), 35)
        self.assertEqual([entry["id"] for entry in data["fields"]], list(range(1, 36)))
        self.assertEqual(
            [entry["name"] for entry in data["fields"]],
            [entry[1] for entry in EXPECTED_FIELDS],
        )
        decay_fast = next(e for e in data["fields"] if e["name"] == "decay-fast")
        self.assertEqual(decay_fast["current"], 992)
        self.assertEqual(decay_fast["default"], 992)
        self.assertEqual(decay_fast["saved"], 992)
        self.assertEqual(decay_fast["min"], 1)
        self.assertEqual(decay_fast["max"], 999)
        pointer_rot = next(e for e in data["fields"] if e["name"] == "ptr-rotation-deg")
        self.assertEqual(pointer_rot["current"], 0)
        self.assertEqual(pointer_rot["min"], -180)
        self.assertEqual(pointer_rot["max"], 180)
        self.assertEqual(
            {e["name"] for e in data["fields"] if e["name"].startswith("ptr-")},
            {entry[1] for entry in EXPECTED_FIELDS if entry[0] >= 27},
        )

        fw = FakeFirmware()
        code, out, err = run_cli(["dump"], fw)
        self.assertEqual(code, 0, msg=err)
        for _, name, _, _, _ in EXPECTED_FIELDS:
            self.assertIn(name, out)
        self.assertIn("CURRENT", out)

        fw = FakeFirmware()
        code, out, err = run_cli(["get", "scale", "decay-fast"], fw)
        self.assertEqual(code, 0, msg=err)
        self.assertEqual(out, "scale = 22\ndecay-fast = 992\n")

        fw = FakeFirmware()
        code, out, err = run_cli(["get", "bogus"], fw)
        self.assertEqual(code, 1)
        self.assertEqual(fw.requests, [])

    def test_export_dts(self):
        fw = FakeFirmware()
        code, out, err = run_cli(
            [
                "set",
                "snap-angle-offset-deg=-30",
                "decay-fast=990",
                "friction=300",
                "ptr-scale-x=150",
                "ptr-rotation-deg=-30",
                "ptr-max-factor=4000",
            ],
            fw,
        )
        self.assertEqual(code, 0, msg=err)

        code, out, err = run_cli(["export-dts"], fw)
        self.assertEqual(code, 0, msg=err)
        lines = out.splitlines()
        self.assertIn("roBa.dtsi", lines[1])
        self.assertIn("&roba_scroll {", lines)
        self.assertIn("&roba_pointer {", lines)
        scroll_body = out.split("&roba_scroll {", 1)[1].split("};", 1)[0]
        pointer_body = out.split("&roba_pointer {", 1)[1].split("};", 1)[0]
        scroll_props = [
            line.strip() for line in scroll_body.splitlines() if line.strip().endswith(";")
        ]
        pointer_props = [
            line.strip() for line in pointer_body.splitlines() if line.strip().endswith(";")
        ]
        self.assertEqual(len(scroll_props), 26)
        self.assertEqual(len(pointer_props), 9)
        for _fid, name, _mn, _mx, _default in EXPECTED_FIELDS:
            if name.startswith("ptr-"):
                self.assertTrue(
                    any(p.startswith(f"{name[4:]} = <") for p in pointer_props),
                    msg=f"missing {name[4:]} in pointer export",
                )
                self.assertFalse(
                    any(p.startswith(f"{name} = <") for p in pointer_props),
                    msg=f"pointer DTS export should strip ptr- from {name}",
                )
            else:
                self.assertTrue(
                    any(p.startswith(f"{name} = <") for p in scroll_props),
                    msg=f"missing {name} in scroll export",
                )
        self.assertIn("decay-fast = <990>;", scroll_props)
        self.assertIn("friction = <300>;", scroll_props)
        self.assertIn("snap-angle-offset-deg = <(-30)>;", scroll_props)
        self.assertIn("scale = <22>;", scroll_props)
        self.assertIn("scale-x = <150>;", pointer_props)
        self.assertIn("rotation-deg = <(-30)>;", pointer_props)
        self.assertIn("max-factor = <4000>;", pointer_props)

    def test_save_revert_reset_commands_and_timeouts(self):
        fw = FakeFirmware()
        self.assertEqual(run_cli(["set", "decay-fast=990"], fw)[0], 0)
        code, out, err = run_cli(["save"], fw)
        self.assertEqual(code, 0, msg=err)
        self.assertIn("has_saved=true", out)
        self.assertIn("dirty=false", out)
        self.assertTrue(fw.has_saved)
        self.assertEqual(fw.fields[16]["saved"], 990)
        self.assertEqual(fw.timeouts[-1], 10000)

        self.assertEqual(run_cli(["set", "decay-fast=985"], fw)[0], 0)
        self.assertEqual(fw.fields[16]["current"], 985)
        code, out, err = run_cli(["revert"], fw)
        self.assertEqual(code, 0, msg=err)
        self.assertIn("reverted:", out)
        self.assertEqual(fw.fields[16]["current"], 990)
        self.assertEqual(fw.timeouts[-1], 2000)

        code, out, err = run_cli(["reset"], fw)
        self.assertEqual(code, 0, msg=err)
        self.assertIn("reset:", out)
        self.assertEqual(fw.fields[16]["current"], 992)
        self.assertFalse(fw.has_saved)
        self.assertEqual(fw.timeouts[-1], 10000)

    def test_timeout_defaults_and_overrides(self):
        cases = [
            (["status"], [2000]),
            (["get", "scale"], [2000]),
            (["set", "scale=5"], [2000]),
            (["revert"], [2000]),
            (["save"], [10000]),
            (["reset"], [10000]),
            (["set", "scale=5", "--save"], [2000, 10000]),
            (["save", "--timeout-ms", "12345"], [12345]),
            (["reset", "--timeout-ms", "15000"], [15000]),
            (["status", "--timeout-ms", "5000"], [5000]),
            (["--timeout-ms", "3000", "status"], [3000]),
            (["preset", "ptr-rot30"], [2000]),
            (["preset", "ptr-balanced"], [2000, 2000]),
            (["preset", "ptr-balanced", "--save"], [2000, 2000, 10000]),
            (["dump", "--json"], [2000] * 36),
        ]
        for argv, expected in cases:
            with self.subTest(argv=argv):
                fw = FakeFirmware()
                code, out, err = run_cli(argv, fw)
                self.assertEqual(code, 0, msg=err)
                self.assertEqual(fw.timeouts, expected)

        # Invalid timeout values are rejected by argparse before transport I/O.
        for argv in (["--timeout-ms", "0", "status"], ["save", "--timeout-ms", "-5"]):
            with self.subTest(argv=argv):
                fw = FakeFirmware()
                with self.assertRaises(SystemExit):
                    run_cli(argv, fw)
                self.assertEqual(fw.requests, [])

    def test_transport_forwards_timeout(self):
        transport = object.__new__(rt.WindowsHidTransport)
        transport._closed = False
        seen = {}
        request = rt.encode_request(7, rt.CMD_SAVE)

        def fake_write(frame, timeout_ms=rt.READ_TIMEOUT_MS):
            seen["write"] = timeout_ms

        def fake_read(timeout_ms):
            seen["read"] = timeout_ms
            frame = bytearray(rt.REPORT_SIZE)
            frame[0] = rt.PROTOCOL_VERSION
            frame[1] = request[1]
            frame[2] = rt.STATUS_OK
            return bytes(frame)

        transport._write_frame = fake_write
        transport._read_frame = fake_read
        response = transport.transact(request, timeout_ms=10000)
        self.assertEqual(response[1], 7)
        self.assertEqual(seen["write"], 10000)
        self.assertGreater(seen["read"], 0)
        self.assertLessEqual(seen["read"], 10000)

    def test_reset_without_settings_returns_error_but_resets_ram(self):
        fw = FakeFirmware()
        fw.settings_supported = False
        self.assertEqual(run_cli(["set", "decay-fast=990"], fw)[0], 0)
        code, out, err = run_cli(["reset"], fw)
        self.assertEqual(code, 1)
        self.assertIn("NOT_SUPPORTED", err)
        self.assertEqual(fw.fields[16]["current"], 992)
        code, out, err = run_cli(["save"], fw)
        self.assertEqual(code, 1)
        self.assertIn("NOT_SUPPORTED", err)
        self.assertFalse(fw.has_saved)

    def test_transport_debug_error_is_reported_cleanly(self):
        fw = FakeFirmware()
        fw.error = rt.TuneTimeoutError("ReadFile timed out after 2000 ms")
        code, out, err = run_cli(["status"], fw)
        self.assertEqual(code, 1)
        self.assertEqual(out, "")
        self.assertIn("ReadFile timed out", err)


if __name__ == "__main__":
    unittest.main()
