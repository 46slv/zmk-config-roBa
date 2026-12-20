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

# Independent copy of the runtime field table used by the tests.
EXPECTED_FIELDS = (
    (1, "scale", 1, 1000, 4),
    (2, "scale-div", 1, 1000, 60),
    (3, "active-low-speed-threshold", 0, 500, 20),
    (4, "active-low-speed-boost", 0, 1000, 0),
    (5, "active-low-speed-eager", 0, 1000, 500),
    (6, "gain", 0, 1000, 500),
    (7, "blend", 0, 1000, 500),
    (8, "start", 1, 500, 12),
    (9, "move", 0, 1000, 20),
    (10, "min-events", 1, 20, 4),
    (11, "decel-samples", 0, 20, 3),
    (12, "decel-ratio", 100, 999, 850),
    (13, "release", 4, 500, 24),
    (14, "fast", 0, 500, 0),
    (15, "slow", 0, 500, 0),
    (16, "decay-fast", 1, 999, 988),
    (17, "decay-slow", 1, 999, 988),
    (18, "decay-tail", 1, 999, 988),
    (19, "friction", 0, 5000, 260),
    (20, "stop", 0, 200, 3),
    (21, "peak-decay", 1, 1000, 990),
    (22, "axis-mode", 0, 1, 0),
    (23, "snap-vertical-sector-deg", 1, 179, 120),
    (24, "snap-angle-offset-deg", -180, 180, 30),
    (25, "snap-lock-ms", 0, 2000, 175),
    (26, "snap-idle-ms", 0, 2000, 175),
)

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

    def transact(self, request):
        request = bytes(request)
        if len(request) != rt.REPORT_SIZE:
            raise AssertionError(f"request length {len(request)}")
        self.requests.append(request)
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
                seq, rt.STATUS_OK, bytes([1, rt.FIELD_COUNT, self._flags()])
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
        self.assertEqual(rt.FIELD_COUNT, 26)
        self.assertEqual(len(rt.FIELD_DEFS), 26)
        self.assertEqual(rt.FIELD_IDS, tuple(range(1, 27)))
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
            rt.resolve_field(27)

    def test_preset_table_matches_spec(self):
        self.assertEqual(set(rt.PRESETS), set(EXPECTED_PRESETS))
        for name, expected in EXPECTED_PRESETS.items():
            self.assertEqual(dict(rt.PRESETS[name]), expected, msg=name)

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
        frame[3] = 1
        frame[4] = 26
        frame[5] = 0x07
        response = rt.decode_response(bytes(frame))
        self.assertEqual(response.version, 1)
        self.assertEqual(response.seq, 9)
        self.assertEqual(response.status, 0)
        status = rt.decode_status(response.payload)
        self.assertEqual(status.abi_version, 1)
        self.assertEqual(status.field_count, 26)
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
        self.assertEqual(status.abi_version, 1)
        self.assertEqual(status.field_count, 26)
        self.assertFalse(status.has_saved)
        self.assertFalse(status.dirty)
        self.assertTrue(status.settings_supported)
        self.assertEqual(fw.requests[-1][3:], bytes(29))

        info = client.get_field("decay-fast")
        self.assertEqual(info.field_id, 16)
        self.assertEqual(info.current, 988)
        self.assertEqual(info.default_val, 988)
        self.assertEqual(info.saved_val, 988)
        self.assertEqual(fw.requests[-1][3], 16)
        self.assertEqual(fw.requests[-1][4:], bytes(28))

        _, infos = client.dump()
        self.assertEqual(len(infos), 26)
        self.assertEqual([item.field_id for item in infos], list(range(1, 27)))
        self.assertEqual(len(fw.requests), 1 + 1 + 27)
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
            ("decel-samples", 2),
            ("decay-fast", 990),
        ]
        flags = client.set_fields(pairs)
        self.assertEqual(len(flags), 2)
        self.assertEqual(fw.commands, [rt.CMD_SET_FIELDS, rt.CMD_SET_FIELDS])
        self.assertEqual(fw.requests[0][3], 5)
        self.assertEqual(fw.requests[1][3], 2)
        # No SAVE is issued by SET (RAM only).
        self.assertNotIn(rt.CMD_SAVE, fw.commands)
        self.assertEqual(fw.fields[1]["current"], 5)
        self.assertEqual(fw.fields[2]["current"], 50)
        self.assertEqual(fw.fields[16]["current"], 990)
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
        # Unknown field is rejected before any request is sent.
        with self.assertRaises(rt.TuneError):
            client.set_fields([("bogus", 1)])
        self.assertEqual(fw.requests, [])
        # Out-of-range value is rejected atomically by the firmware model.
        with self.assertRaises(rt.TuneStatusError):
            client.set_fields([("decay-fast", 5000)])
        self.assertEqual(fw.fields[16]["current"], 988)
        with self.assertRaises(rt.TuneStatusError):
            client.set_fields([("decay-fast", 990), ("friction", 999999)])
        self.assertEqual(fw.fields[16]["current"], 988)
        self.assertEqual(fw.fields[19]["current"], 260)


class CliCommandTests(unittest.TestCase):
    def test_preset_each_preset_and_save(self):
        for name, expected in EXPECTED_PRESETS.items():
            with self.subTest(preset=name):
                expected_pairs = [(field, value) for field, value in expected.items()]

                fw = FakeFirmware()
                code, out, err = run_cli(["preset", name], fw)
                self.assertEqual(code, 0, msg=err)
                self.assertEqual(err, "")
                self.assertIn(f"preset {name}:", out)
                self.assertIn("applied 9 field(s) in 2 batch(es)", out)
                self.assertEqual(fw.commands, [rt.CMD_SET_FIELDS, rt.CMD_SET_FIELDS])
                self.assertNotIn(rt.CMD_SAVE, fw.commands)
                for field, value in expected_pairs:
                    fid = rt.FIELD_NAME_TO_ID[field]
                    self.assertEqual(fw.fields[fid]["current"], value, msg=field)
                self.assertEqual(fw.requests[0][3], 5)
                self.assertEqual(fw.requests[1][3], 4)
                # Request padding after the used payload must be zero.
                self.assertEqual(fw.requests[0][4 + 5 * 5 :], bytes(32 - 29))
                self.assertEqual(fw.requests[1][4 + 5 * 4 :], bytes(32 - 24))
                self.assertFalse(fw.has_saved)

                fw = FakeFirmware()
                code, out, err = run_cli(["preset", name, "--save"], fw)
                self.assertEqual(code, 0, msg=err)
                self.assertEqual(
                    fw.commands,
                    [rt.CMD_SET_FIELDS, rt.CMD_SET_FIELDS, rt.CMD_SAVE],
                )
                self.assertIn("saved:", out)
                for field, value in expected_pairs:
                    fid = rt.FIELD_NAME_TO_ID[field]
                    self.assertEqual(fw.fields[fid]["current"], value, msg=field)
                    self.assertEqual(fw.fields[fid]["saved"], value, msg=field)
                differs_from_defaults = any(
                    value
                    != {
                        entry[1]: entry[4]
                        for entry in EXPECTED_FIELDS
                    }[field]
                    for field, value in expected_pairs
                )
                self.assertEqual(fw.has_saved, differs_from_defaults)

    def test_preset_list_does_not_touch_device(self):
        code, out, err = run_cli(["preset", "--list"])
        self.assertEqual(code, 0)
        self.assertEqual(err, "")
        for name in EXPECTED_PRESETS:
            self.assertIn(f"{name}:", out)

        fw = FakeFirmware()
        code, out, err = run_cli(["preset", "--list"], fw)
        self.assertEqual(code, 0)
        self.assertEqual(fw.requests, [])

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
        self.assertEqual(fw.fields[16]["saved"], 990)
        self.assertEqual(fw.fields[19]["saved"], 300)
        self.assertTrue(fw.has_saved)
        self.assertIn("saved:", out)

    def test_set_validation_errors(self):
        fw = FakeFirmware()
        code, out, err = run_cli(["set", "not-a-field=1"], fw)
        self.assertEqual(code, 1)
        self.assertEqual(out, "")
        self.assertIn("unknown field", err)
        self.assertEqual(fw.requests, [])

        code, out, err = run_cli(["set", "decay-fast=notanint"], fw)
        self.assertEqual(code, 1)
        self.assertIn("invalid integer", err)
        self.assertEqual(fw.requests, [])

        code, out, err = run_cli(["set", "decay-fast"], fw)
        self.assertEqual(code, 1)
        self.assertIn("expected field=value", err)

    def test_status_dump_json_and_get(self):
        fw = FakeFirmware()
        code, out, err = run_cli(["status"], fw)
        self.assertEqual(code, 0, msg=err)
        self.assertIn("abi_version: 1", out)
        self.assertIn("field_count: 26", out)
        self.assertIn("has_saved: false", out)
        self.assertIn("settings_supported: true", out)

        fw = FakeFirmware()
        code, out, err = run_cli(["dump", "--json"], fw)
        self.assertEqual(code, 0, msg=err)
        data = json.loads(out)
        self.assertEqual(data["protocol_version"], 1)
        self.assertEqual(data["status"]["abi_version"], 1)
        self.assertEqual(data["status"]["field_count"], 26)
        self.assertFalse(data["status"]["dirty"])
        self.assertTrue(data["status"]["settings_supported"])
        self.assertEqual(len(data["fields"]), 26)
        self.assertEqual([entry["id"] for entry in data["fields"]], list(range(1, 27)))
        self.assertEqual(
            [entry["name"] for entry in data["fields"]],
            [entry[1] for entry in EXPECTED_FIELDS],
        )
        decay_fast = next(e for e in data["fields"] if e["name"] == "decay-fast")
        self.assertEqual(decay_fast["current"], 988)
        self.assertEqual(decay_fast["default"], 988)
        self.assertEqual(decay_fast["saved"], 988)
        self.assertEqual(decay_fast["min"], 1)
        self.assertEqual(decay_fast["max"], 999)

        fw = FakeFirmware()
        code, out, err = run_cli(["dump"], fw)
        self.assertEqual(code, 0, msg=err)
        for _, name, _, _, _ in EXPECTED_FIELDS:
            self.assertIn(name, out)
        self.assertIn("CURRENT", out)

        fw = FakeFirmware()
        code, out, err = run_cli(["get", "scale", "decay-fast"], fw)
        self.assertEqual(code, 0, msg=err)
        self.assertEqual(out, "scale = 4\ndecay-fast = 988\n")

        fw = FakeFirmware()
        code, out, err = run_cli(["get", "bogus"], fw)
        self.assertEqual(code, 1)
        self.assertEqual(fw.requests, [])

    def test_export_dts(self):
        fw = FakeFirmware()
        code, out, err = run_cli(
            ["set", "snap-angle-offset-deg=-30", "decay-fast=990", "friction=300"],
            fw,
        )
        self.assertEqual(code, 0, msg=err)

        code, out, err = run_cli(["export-dts"], fw)
        self.assertEqual(code, 0, msg=err)
        lines = out.splitlines()
        self.assertIn("roBa.dtsi", lines[1])
        for _, name, _, _, _ in EXPECTED_FIELDS:
            self.assertTrue(
                any(line.strip().startswith(f"{name} = <") for line in lines),
                msg=f"missing {name} in export-dts",
            )
        self.assertIn("        decay-fast = <990>;", lines)
        self.assertIn("        friction = <300>;", lines)
        self.assertIn("        snap-angle-offset-deg = <(-30)>;", lines)
        self.assertIn("        scale = <4>;", lines)
        dts_body = "\n".join(line for line in lines if line.strip().endswith(";"))
        self.assertEqual(len(dts_body.splitlines()), 26)

    def test_save_revert_reset_commands(self):
        fw = FakeFirmware()
        self.assertEqual(run_cli(["set", "decay-fast=990"], fw)[0], 0)
        code, out, err = run_cli(["save"], fw)
        self.assertEqual(code, 0, msg=err)
        self.assertIn("has_saved=true", out)
        self.assertIn("dirty=false", out)
        self.assertTrue(fw.has_saved)
        self.assertEqual(fw.fields[16]["saved"], 990)

        self.assertEqual(run_cli(["set", "decay-fast=985"], fw)[0], 0)
        self.assertEqual(fw.fields[16]["current"], 985)
        code, out, err = run_cli(["revert"], fw)
        self.assertEqual(code, 0, msg=err)
        self.assertIn("reverted:", out)
        self.assertEqual(fw.fields[16]["current"], 990)

        code, out, err = run_cli(["reset"], fw)
        self.assertEqual(code, 0, msg=err)
        self.assertIn("reset:", out)
        self.assertEqual(fw.fields[16]["current"], 988)
        self.assertFalse(fw.has_saved)

    def test_reset_without_settings_returns_error_but_resets_ram(self):
        fw = FakeFirmware()
        fw.settings_supported = False
        self.assertEqual(run_cli(["set", "decay-fast=990"], fw)[0], 0)
        code, out, err = run_cli(["reset"], fw)
        self.assertEqual(code, 1)
        self.assertIn("NOT_SUPPORTED", err)
        self.assertEqual(fw.fields[16]["current"], 988)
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
