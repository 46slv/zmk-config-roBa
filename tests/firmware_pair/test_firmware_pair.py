import hashlib
import json
from pathlib import Path
import struct
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools"))
from roba_firmware_pair import END, START0, START1, extract_marker, pair

COMMIT = "c" * 40
SET = "gha-123456-1"
BUILD_ID = hashlib.sha256(f"roba-build-v1:{COMMIT}:{SET}".encode()).hexdigest()[:16]


def marker(side, ident=BUILD_ID):
    return f"ROBA-BUILD1:{side}:{ident}:{COMMIT};".encode()


def uf2(payload, start=0x26000):
    data = bytes(246) + payload
    chunks = [data[i:i + 256] for i in range(0, len(data), 256)]
    pages = []
    for i, part in enumerate(chunks):
        header = struct.pack("<8I", START0, START1, 0, start + 256 * i, len(part),
                             i, len(chunks), 0)
        pages.append(header + part + bytes(476 - len(part)) + struct.pack("<I", END))
    return b"".join(reversed(pages))


class PairTest(unittest.TestCase):
    def test_marker_crosses_blocks_and_blocks_may_be_out_of_order(self):
        self.assertEqual(extract_marker(uf2(marker("R"))), ("R", BUILD_ID, COMMIT))

    def test_legacy_and_invalid_payload_reject(self):
        for payload in (uf2(b"v1 legacy image"), uf2(marker("R"))[:-40],
                        uf2(marker("L") + marker("R")), uf2(marker("R")) * 2):
            with self.assertRaises(ValueError):
                extract_marker(payload)

    def test_distinct_firmware_bytes_make_side_specific_file_hashes(self):
        with tempfile.TemporaryDirectory() as tmp:
            d = Path(tmp)
            inputs = {side: d / f"{side}.uf2" for side in ("R", "L")}
            for side, f in inputs.items():
                f.write_bytes(uf2(marker(side)))
            pair(inputs, d / "pair", COMMIT, SET)
            m = json.loads((d / "pair" / "manifest.json").read_text())
            self.assertEqual(m["build_id"], BUILD_ID)
            self.assertEqual(m["git_commit"], COMMIT)
            self.assertNotEqual(m["sides"]["R"]["sha256"], m["sides"]["L"]["sha256"])
            for side in ("R", "L"):
                f = d / "pair" / m["sides"][side]["file"]
                self.assertEqual(f.read_bytes(), inputs[side].read_bytes())

    def test_mixed_or_swapped_pair_never_written(self):
        with tempfile.TemporaryDirectory() as tmp:
            d = Path(tmp)
            for invalid in (uf2(marker("L", "b" * 16)), uf2(marker("R"))):
                right, left = d / "right.uf2", d / "left.uf2"
                right.write_bytes(uf2(marker("R")))
                left.write_bytes(invalid)
                with self.assertRaises(ValueError):
                    pair({"R": right, "L": left}, d / "invalid", COMMIT, SET)
                self.assertFalse((d / "invalid").exists())
