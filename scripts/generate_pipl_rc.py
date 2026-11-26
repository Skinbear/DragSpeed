#!/usr/bin/env python3
"""
Generates exact byte-for-byte Adobe After Effects Windows PiPL binary (.bin)
and Win32 resource script (.rc) without relying on legacy 32-bit PiPLtool.exe.
Verified directly against AE 2026 native .aex PiPL resource structures.
"""

import os
import re
import struct
import sys

# Name, match name and version come from src/common/DragSpeedShared.h (single source of truth).
SHARED_H = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "src", "common", "DragSpeedShared.h")
STAGES = {"PF_Stage_DEVELOP": 0, "PF_Stage_ALPHA": 1, "PF_Stage_BETA": 2, "PF_Stage_RELEASE": 3}


def read_shared_defines() -> dict:
    defs = {}
    with open(SHARED_H, encoding="utf-8") as f:
        for line in f:
            m = re.match(r"\s*#define\s+(DRAGSPEED_\w+)\s+(\"[^\"]*\"|\S+)", line)
            if m:
                value = m.group(2)
                defs[m.group(1)] = value[1:-1] if value.startswith('"') else value
    return defs


def pf_version(vers: int, subvers: int, bugvers: int, stage: int, build: int) -> int:
    # Same bit layout as PF_VERSION() in AE_Effect.h
    return (((vers >> 3) & 0xF) << 26) | ((vers & 0x7) << 19) | ((subvers & 0xF) << 15) | \
           ((bugvers & 0xF) << 11) | ((stage & 0x3) << 9) | (build & 0x1FF)


def fourcc_le(tag: str) -> bytes:
    assert len(tag) == 4
    return tag.encode("ascii")[::-1]


def pad4(data: bytes) -> bytes:
    rem = len(data) % 4
    return data if rem == 0 else data + (b"\x00" * (4 - rem))


def make_prop(key: str, raw_payload: bytes, declared_len: int = None) -> bytes:
    aligned = pad4(raw_payload)
    length_field = len(aligned) if declared_len is None else declared_len
    return (
        fourcc_le("8BIM")
        + fourcc_le(key)
        + struct.pack("<II", 0, length_field)
        + aligned
    )


def make_pstring(text: str, encoding: str = "ascii") -> bytes:
    # The effect NAME is read by AE in the Windows ANSI code page (measured in AE 2026 on a
    # Chinese system: UTF-8 bytes showed as mojibake), so it is stored as GBK (cp936).
    # Parameter names are UTF-8 (PF_OutFlag2_STRINGS_ARE_UTF8, eGL2 bit 30).
    raw = text.encode(encoding)
    assert len(raw) < 256
    return bytes([len(raw)]) + raw


def make_cstring(text: str) -> bytes:
    return text.encode("ascii") + b"\x00"


def build_effect_pipl() -> bytes:
    d = read_shared_defines()
    version = pf_version(int(d["DRAGSPEED_MAJOR_VERSION"]), int(d["DRAGSPEED_MINOR_VERSION"]),
                         int(d["DRAGSPEED_BUG_VERSION"]), STAGES[d["DRAGSPEED_STAGE_VERSION"]],
                         int(d["DRAGSPEED_BUILD_VERSION"]))
    props = [
        make_prop("kind", fourcc_le("eFKT")),
        make_prop("name", make_pstring(d["DRAGSPEED_EFFECT_NAME"], "gbk")),
        make_prop("catg", make_pstring(d["DRAGSPEED_EFFECT_CATEGORY"])),
        make_prop("8664", make_cstring("EffectMain")),
        make_prop("ePVR", struct.pack("<HH", 2, 0)),
        make_prop("eSVR", struct.pack("<HH", 13, 29)),
        make_prop("eVER", struct.pack("<I", version)),
        make_prop("eINF", struct.pack("<H", 0), declared_len=2),
        make_prop("eGLO", struct.pack("<I", 0x02000002)),  # must equal out_flags in GlobalSetup
        make_prop("eGL2", struct.pack("<I", 0x48021400)),  # must equal out_flags2 in GlobalSetup
        make_prop("eMNA", make_pstring(d["DRAGSPEED_EFFECT_MATCH_NAME"])),
        make_prop("aeFL", struct.pack("<I", 8)),
        make_prop("eURL", make_pstring("https://adobe.com")),
    ]
    header = struct.pack("<HII", 1, 0, len(props))
    return header + b"".join(props)


def build_aegp_pipl() -> bytes:
    props = [
        make_prop("kind", fourcc_le("AEgx")),
        make_prop("name", make_pstring("DragSpeed Controller")),
        make_prop("catg", make_pstring("General Plugin")),
        make_prop("vers", struct.pack("<I", 65536)),
        make_prop("8664", make_cstring("EntryPointFunc")),
    ]
    header = struct.pack("<HII", 1, 0, len(props))
    return header + b"".join(props)


def main() -> None:
    if len(sys.argv) != 4:
        print("Usage: generate_pipl_rc.py <effect|aegp> <out.bin> <out.rc>", file=sys.stderr)
        sys.exit(1)

    mode, bin_path, rc_path = sys.argv[1], sys.argv[2], sys.argv[3]
    os.makedirs(os.path.dirname(os.path.abspath(bin_path)), exist_ok=True)
    os.makedirs(os.path.dirname(os.path.abspath(rc_path)), exist_ok=True)

    payload = build_effect_pipl() if mode == "effect" else build_aegp_pipl()
    with open(bin_path, "wb") as f:
        f.write(payload)

    escaped_bin = os.path.abspath(bin_path).replace("\\", "/")
    with open(rc_path, "w", encoding="utf-8") as f:
        f.write(f'16000 PiPL "{escaped_bin}"\n')


if __name__ == "__main__":
    main()
