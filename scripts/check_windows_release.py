"""Reject debug metadata in packaged PE32 and PE32+ binaries."""
import struct
import sys
from pathlib import Path


def check(path):
    data = Path(path).read_bytes()
    (pe,) = struct.unpack_from("<I", data, 0x3C)
    if data[:2] != b"MZ" or data[pe:pe + 4] != b"PE\0\0":
        raise ValueError("expected a Windows PE binary")
    _, section_count, _, symbol_table, symbol_count, optional_size, _ = struct.unpack_from(
        "<HHIIIHH", data, pe + 4
    )
    if symbol_table or symbol_count:
        raise ValueError("contains a COFF symbol table")
    optional = pe + 24
    (magic,) = struct.unpack_from("<H", data, optional)
    directories = {0x10B: 96, 0x20B: 112}.get(magic)
    if directories is None or optional_size < directories:
        raise ValueError("invalid PE optional header")
    (directory_count,) = struct.unpack_from("<I", data, optional + directories - 4)
    if directory_count > 6:
        if optional_size < directories + 7 * 8:
            raise ValueError("truncated PE data directories")
        debug = struct.unpack_from("<II", data, optional + directories + 6 * 8)
        if any(debug):
            raise ValueError("contains a PE debug directory")
    section_table = optional + optional_size
    for i in range(section_count):
        (name,) = struct.unpack_from("<8s", data, section_table + 40 * i)
        if name.startswith((b".debug", b".zdebug", b".stab", b"/")):
            raise ValueError(f"contains debug or long section name {name.rstrip(bytes(1))!r}")


if __name__ == "__main__":
    failed = False
    for binary in sys.argv[1:]:
        try:
            check(binary)
        except (OSError, ValueError, struct.error) as error:
            print(f"{binary}: {error}", file=sys.stderr)
            failed = True
    sys.exit(int(failed))
