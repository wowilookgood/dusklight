#!/usr/bin/env python3
"""Strip the -ffile-prefix-map prefix ('build/dusklight/') from a symgen v2 manifest so
file-local hook names match 'src/...#name', then write both uncompressed and zstd-compressed blobs."""
import argparse
import pathlib
import struct
import subprocess
import sys

SYMDB_MAGIC = b"SYMGEN\0\0"
SYMDB_VERSION = 2
PREFIX = "build/dusklight/"


def fnv1a64(data: bytes) -> int:
    h = 0xCBF29CE484222325
    for b in data:
        h ^= b
        h = (h * 0x100000001B3) & 0xFFFFFFFFFFFFFFFF
    return h


def normalize(raw_path: pathlib.Path, compressed_path: pathlib.Path) -> None:
    data = raw_path.read_bytes()
    if len(data) < 72:
        raise SystemExit(f"normalize_symdb: {raw_path} is truncated")
    magic, version, compression, ulen, clen, idlen, build_id, count = struct.unpack_from("<8sIIQQI32sI", data, 0)
    if magic != SYMDB_MAGIC or version != SYMDB_VERSION or compression != 0 or ulen != clen or 72 + ulen > len(data):
        raise SystemExit(f"normalize_symdb: {raw_path} is not an uncompressed symgen v2 manifest")

    payload = data[72:72 + ulen]
    strings = payload[count * 24:]
    entries = []
    new_strings = bytearray()
    str_map: dict[bytes, int] = {}
    stripped = 0

    for i in range(count):
        _old_hash, rva, name_off, flags = struct.unpack_from("<QQII", payload, i * 24)
        end = strings.find(b"\0", name_off)
        if end < 0:
            raise SystemExit("normalize_symdb: name outside string table")
        name = strings[name_off:end].decode("utf-8", "replace")
        if name.startswith(PREFIX):
            name = name[len(PREFIX):]
            stripped += 1
        encoded = name.encode("utf-8")
        off = str_map.get(encoded)
        if off is None:
            off = len(new_strings)
            str_map[encoded] = off
            new_strings += encoded + b"\0"
        entries.append((fnv1a64(encoded), rva, off, flags, encoded))

    entries.sort(key=lambda e: (e[0], e[4], e[1]))
    new_payload = bytearray(len(entries) * 24 + len(new_strings))
    for i, (h, rva, off, flags, _) in enumerate(entries):
        struct.pack_into("<QQII", new_payload, i * 24, h, rva, off, flags)
    new_payload[len(entries) * 24:] = new_strings
    new_payload_bytes = bytes(new_payload)

    raw_hdr = struct.pack("<8sIIQQI32sI", SYMDB_MAGIC, SYMDB_VERSION, 0,
                          len(new_payload_bytes), len(new_payload_bytes), idlen, build_id, len(entries))
    raw_path.write_bytes(raw_hdr + new_payload_bytes)

    zstd_blob = subprocess.run(["zstd", "-q", "-15", "-c"], input=new_payload_bytes,
                               capture_output=True, check=True).stdout
    comp_hdr = struct.pack("<8sIIQQI32sI", SYMDB_MAGIC, SYMDB_VERSION, 1,
                           len(new_payload_bytes), len(zstd_blob), idlen, build_id, len(entries))
    compressed_path.parent.mkdir(parents=True, exist_ok=True)
    compressed_path.write_bytes(comp_hdr + zstd_blob)
    print(f"normalize_symdb: {len(entries)} symbols ({stripped} path prefix(es) stripped)")


def main(argv=None) -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--raw", required=True, type=pathlib.Path)
    ap.add_argument("--compressed", required=True, type=pathlib.Path)
    args = ap.parse_args(argv)
    normalize(args.raw, args.compressed)
    return 0


if __name__ == "__main__":
    sys.exit(main())
