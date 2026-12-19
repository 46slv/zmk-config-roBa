#!/usr/bin/env python3
"""Bundle matching roBa UF2s and verify embedded build provenance, without flashing."""
import argparse
import hashlib
import json
from pathlib import Path
import re
import struct

MARKER = re.compile(rb"ROBA-BUILD1:([RL]):([0-9a-f]{16}):([0-9a-f]{40});")
START0, START1, END = 0x0A324655, 0x9E5D5157, 0x0AB16F30


def extract_marker(raw):
    blocks = {}
    if not raw or len(raw) % 512:
        raise ValueError("not a complete UF2 file")
    for off in range(0, len(raw), 512):
        a, b, flags, address, size = struct.unpack_from("<5I", raw, off)
        if (a, b) != (START0, START1) or struct.unpack_from("<I", raw, off + 508)[0] != END:
            raise ValueError("invalid UF2 block header")
        if flags & 1:
            continue
        if not 0 < size <= 476 or address in blocks:
            raise ValueError("invalid or duplicate UF2 payload")
        blocks[address] = raw[off + 32:off + 32 + size]
    runs = []
    cursor = None
    for address, payload in sorted(blocks.items()):
        if cursor is not None and address < cursor:
            raise ValueError("overlapping UF2 payloads")
        if cursor == address:
            runs[-1].extend(payload)
        else:
            runs.append(bytearray(payload))
        cursor = address + len(payload)
    matches = [tuple(v.decode("ascii") for v in match.groups())
               for run in runs for match in MARKER.finditer(run)]
    if len(matches) != 1:
        raise ValueError("missing or ambiguous roBa identity; old firmware is not identified")
    return matches[0]


def pair(inputs, output, commit, build_set, run_url=None):
    if not re.fullmatch(r"[0-9a-f]{40}", commit) or not re.fullmatch(r"[A-Za-z0-9_.-]+", build_set):
        raise ValueError("invalid expected Git commit or build-set name")
    expected = hashlib.sha256(f"roba-build-v1:{commit}:{build_set}".encode()).hexdigest()[:16]
    entries = {}
    artifacts = {}
    for side in ("R", "L"):
        path = inputs[side]
        raw = path.read_bytes()
        if extract_marker(raw) != (side, expected, commit):
            raise ValueError(f"{side}: wrong half, Git commit or build set")
        filename = f"roBa_{side}-{expected}.uf2"
        artifacts[filename] = raw
        entries[side] = {"file": filename, "sha256": hashlib.sha256(raw).hexdigest(),
                         "bytes": len(raw)}

    output.mkdir(parents=True, exist_ok=False)
    for filename, raw in artifacts.items():
        (output / filename).write_bytes(raw)
    manifest = {"schema": "roba-firmware-pair/v1", "git_commit": commit, "build_set": build_set,
                "build_id": expected, "run_url": run_url, "sides": entries}
    (output / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
    print(f"Built roBa pair {expected}: {commit}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--right", type=Path, required=True)
    parser.add_argument("--left", type=Path, required=True)
    parser.add_argument("--commit", required=True)
    parser.add_argument("--build-set", required=True)
    parser.add_argument("--run-url")
    parser.add_argument("--out", type=Path, required=True)
    a = parser.parse_args()
    pair({"R": a.right, "L": a.left}, a.out, a.commit, a.build_set, a.run_url)


if __name__ == "__main__":
    main()
