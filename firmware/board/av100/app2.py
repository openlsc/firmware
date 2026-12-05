#!/usr/bin/env python3
"""Unpack, pack and verify the LSC 3225730 APP2 partition (Anyka "fast fs", FAST V1.0.07).

Layout, decoded from the stock SPL (0x80f02044) and kernel (0xc047b898); see docs/av100/app2-format.md:

  [F\n<run_len>\n]        optional: SPL preloads run_len bytes to 0x83a00000 (stock: absent)
  S\n<n>\n[\n...]          n = bytes of the ROOTFS cpio the SPL loads (stock 2048); the kernel skips it
  [name]<t>\n[?\n<4>]<size>\n  one per file, at most 30; '?' carries 4 check bytes (stock: the
                          payload's first 4 bytes, the LZ4 legacy magic of the initrd)
  E\n                     end of the file list
  v\n<params>e\n          fast-start parameters, raw bytes (stock 05 02 02 04 00 1e 00 04)
  (newline filler after the S line keeps the payloads 4-byte aligned; stock needs none)
  payloads                 back to back in list order (type '@' files come from the CONFIG mtd
                          instead and take no space here), then zero fill to the next 4 KiB sector and erased 0xFF to the partition end

Types: none = 0 (plain file, e.g. the ISP .conf), '*' exec (app_fast), '&' module, '#' initrd, '$' param, '!' 5, '@' config, '.' 7.

  app2.py unpack APP2.bin OUTDIR     writes OUTDIR/manifest.json and OUTDIR/files/<name>
  app2.py pack OUTDIR APP2.bin       rebuilds the partition image from that directory
  app2.py verify APP2.bin            parses and checks an image, prints its layout
"""
import argparse
import hashlib
import json
import os
import sys
from pathlib import Path

PART_SIZE = 4374528          # APP2, 4272 KiB at 0x3C4000
SPL_HEADER_READ = 0x19000    # the SPL copies this much of APP2 for the kernel to parse
KERNEL_HEADER_MAX = 0x3ff    # the kernel stops looking for entries past this offset
SPL_RUN_MAX = 0x5fffff
MAX_FILES = 30
SECTOR = 0x1000              # stock: zero fill to the next 4 KiB sector, then erased flash (0xFF)
SIGN_TRAILER = 0x1000        # last 4 KiB of the partition: release signature (firmware/verify/trailer.h)
TYPES = {"*": 1, "&": 2, "#": 3, "$": 4, "!": 5, "@": 6, ".": 7}


class FormatError(ValueError):
    pass


def _line(buf, pos):
    end = buf.index(b"\n", pos)
    return buf[pos:end], end + 1


def _num(raw, what):
    if not raw.isdigit():
        raise FormatError(f"{what}: expected decimal digits, got {raw!r}")
    return int(raw)


def parse(buf):
    """Return (manifest, data_offset). Raises FormatError on anything the loaders would not accept."""
    pos, man = 0, {}
    if buf[:2] == b"F\n":
        raw, pos = _line(buf, 2)
        man["run_len"] = _num(raw, "F")
    if buf[pos:pos + 2] != b"S\n":
        raise FormatError("no S start mark")
    raw, pos = _line(buf, pos + 2)
    man["rootfs_len"] = _num(raw, "S")
    fill = 0
    while buf[pos:pos + 1] == b"\n":     # alignment filler: the SPL stopped at the first newline, the kernel skips to '['
        pos, fill = pos + 1, fill + 1
    if fill:
        man["fill"] = fill
    files = []
    while buf[pos:pos + 1] == b"[":
        end = buf.index(b"]", pos)
        name = buf[pos + 1:end].decode("ascii")
        t = chr(buf[end + 1])
        if t == "\n":              # no marker: type 0, a plain file (the ISP tuning .conf)
            t, pos = "", end + 2
        elif t in TYPES and buf[end + 2:end + 3] == b"\n":
            pos = end + 3
        else:
            raise FormatError(f"{name}: bad type marker {t!r}")
        ent = {"name": name, "type": t}
        if buf[pos:pos + 2] == b"?\n":
            ent["check"] = buf[pos + 2:pos + 6].hex()
            pos += 6
        raw, pos = _line(buf, pos)
        ent["size"] = _num(raw, name)
        files.append(ent)
    if not files or len(files) > MAX_FILES:
        raise FormatError(f"{len(files)} file entries (1..{MAX_FILES} allowed)")
    if buf[pos:pos + 2] != b"E\n":
        raise FormatError("no E after the file list")
    pos += 2
    if buf[pos:pos + 2] != b"v\n":
        raise FormatError("no v parameter block")
    end = buf.index(b"e\n", pos + 2)
    man["params"] = buf[pos + 2:end].hex()
    data = end + 2
    if data > KERNEL_HEADER_MAX:
        raise FormatError(f"header is {data} bytes; the kernel parses at most {KERNEL_HEADER_MAX}")
    man["files"] = files
    return man, data


def layout(man, data):
    off, out = data, []
    for ent in man["files"]:
        if ent["type"] == "@":
            out.append(None)
            continue
        out.append(off)
        off += ent["size"]
    return out, off


def check(buf, man, data):
    """Content checks beyond the grammar; returns a list of problems."""
    probs = []
    offs, end = layout(man, data)
    if end > len(buf):
        probs.append(f"payloads end at {end}, image is {len(buf)} bytes")
    pad = -end % SECTOR
    tail = buf[end + pad:]
    if len(buf) >= SIGN_TRAILER and buf[-SIGN_TRAILER:-SIGN_TRAILER + 4] == b"AKSG":   # signed: trailer checked by openlsc-verify
        tail = buf[end + pad:-SIGN_TRAILER]
        if end + pad > len(buf) - SIGN_TRAILER:
            probs.append("payloads run into the signature trailer")
    if any(buf[end:end + pad]) or tail.strip(b"\xff"):
        probs.append("tail after the last payload is not zero fill to the sector, then erased 0xFF")
    if "run_len" in man and man["run_len"] > SPL_RUN_MAX:
        probs.append("F run_len above the SPL limit")
    p = bytes.fromhex(man["params"])
    if len(p) >= 4 and not (p[0] <= 10 and p[1] <= 3 and p[2] <= 2):
        probs.append(f"params {p[:4].hex()} out of the kernel's accepted range")
    for ent, off in zip(man["files"], offs):
        if off is None or "check" not in ent:
            continue
        if buf[off:off + 4].hex() != ent["check"]:
            probs.append(f"{ent['name']}: check bytes {ent['check']} != payload start {buf[off:off + 4].hex()}")
    for ent, off in zip(man["files"], offs):
        if off is not None and off % 4:
            probs.append(f"{ent['name']}: payload starts unaligned at {off} (stock payloads are 4-byte aligned)")
    if sum(1 for e in man["files"] if e["type"] == "#") != 1:
        probs.append("expected exactly one '#' initrd entry")
    return probs


def header(man):
    out = bytearray()
    if "run_len" in man:
        out += b"F\n%d\n" % man["run_len"]
    out += b"S\n%d\n" % man["rootfs_len"] + b"\n" * man.get("fill", 0)
    for ent in man["files"]:
        out += b"[" + ent["name"].encode("ascii") + b"]" + ent["type"].encode() + b"\n"
        if "check" in ent:
            out += b"?\n" + bytes.fromhex(ent["check"])
        out += b"%d\n" % ent["size"]
    out += b"E\nv\n" + bytes.fromhex(man["params"]) + b"e\n"
    return bytes(out)


def unpack(image, outdir):
    buf = Path(image).read_bytes()
    man, data = parse(buf)
    probs = check(buf, man, data)
    if probs:
        raise FormatError("; ".join(probs))
    files = Path(outdir) / "files"
    files.mkdir(parents=True, exist_ok=False)
    offs, _ = layout(man, data)
    for ent, off in zip(man["files"], offs):
        if off is None:
            continue
        blob = buf[off:off + ent["size"]]
        (files / ent["name"]).write_bytes(blob)
        ent["sha256"] = hashlib.sha256(blob).hexdigest()
    man["source_sha256"] = hashlib.sha256(buf).hexdigest()
    (Path(outdir) / "manifest.json").write_text(json.dumps(man, indent=2) + "\n")
    return man


def pack(indir, image, size=PART_SIZE, align=True):
    man = json.loads((Path(indir) / "manifest.json").read_text())
    body = bytearray()
    for ent in man["files"]:
        if ent["type"] == "@":
            continue
        blob = (Path(indir) / "files" / ent["name"]).read_bytes()
        ent["size"] = len(blob)
        if ent.get("check_from_payload", "check" in ent):
            ent["check"] = blob[:4].hex()
        body += blob
    man.pop("fill", None)
    if align:   # payloads start 4-byte aligned, as in stock: pad with newlines after the S line
        man["fill"] = -len(header(man)) % 4
        if not man["fill"]:
            man.pop("fill")
    hdr = header(man)
    out = hdr + body
    room = size - SIGN_TRAILER   # the signature trailer stays erased until openlsc-sign fills it
    if len(out) > room:
        raise FormatError(f"image is {len(out)} bytes, partition holds {room} before the {SIGN_TRAILER} B signature trailer ({len(out) - room} over)")
    out += bytes(-len(out) % SECTOR)
    out += b"\xff" * (size - len(out))
    m2, data = parse(out)
    probs = check(out, m2, data)
    if probs:
        raise FormatError("; ".join(probs))
    tmp = Path(str(image) + ".tmp")
    tmp.write_bytes(out)
    os.replace(tmp, image)
    return len(hdr) + len(body)


def verify(image):
    buf = Path(image).read_bytes()
    man, data = parse(buf)
    offs, end = layout(man, data)
    print(f"size {len(buf)} (partition {PART_SIZE}), header {data} B, payload end {end}, free {len(buf) - end}")
    print(f"S rootfs_len {man['rootfs_len']}, params {man['params']}" + (f", F run_len {man['run_len']}" if "run_len" in man else ""))
    for ent, off in zip(man["files"], offs):
        print(f"  {ent['type'] or '-'} {ent['name']:<22} {ent['size']:>8}  @{off if off is not None else 'CONFIG mtd'}")
    probs = check(buf, man, data)
    if len(buf) != PART_SIZE:
        probs.append(f"image is {len(buf)} bytes, not the partition size {PART_SIZE}")
    for p in probs:
        print("PROBLEM:", p)
    return not probs


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    u = sub.add_parser("unpack"); u.add_argument("image"); u.add_argument("outdir")
    p = sub.add_parser("pack"); p.add_argument("indir"); p.add_argument("image")
    v = sub.add_parser("verify"); v.add_argument("image")
    a = ap.parse_args()
    try:
        if a.cmd == "unpack":
            man = unpack(a.image, a.outdir)
            print(f"{len(man['files'])} files -> {a.outdir}")
        elif a.cmd == "pack":
            used = pack(a.indir, a.image)
            print(f"{a.image}: {used} bytes used of {PART_SIZE} ({PART_SIZE - used} free)")
        else:
            sys.exit(0 if verify(a.image) else 1)
    except (FormatError, ValueError, OSError) as e:
        sys.exit(f"app2: {e}")


if __name__ == "__main__":
    main()
