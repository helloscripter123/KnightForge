#!/usr/bin/env python3
"""Build the afc2 artifacts the host uploads during the live jailbreak.

Mirrors FirmwareKit's SystemEdits.installAFC2 for iOS 7.1+ (XPC style afcd):
  * run/assets/afc2/afc2d                 stock afcd patched to serve "/" as
                                          com.apple.afc2, code pages re-hashed
                                          and CS_ADHOC set (Activation.signed)
  * run/assets/afc2/com.apple.afc2.plist  launchd job copied from afcd's job
  * run/assets/afc2/Services.plist        lockdownd's embedded service table
                                          + com.apple.afc2 (iOS 10 has no
                                          external Lockdown/Services.plist;
                                          this file is a best-effort artifact)

Run offline on the PC (no emulator needed).
"""
import hashlib
import os
import plistlib
import struct
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
RFS = os.path.join(ROOT, "temp", "rfs")
OUT = os.path.join(ROOT, "run", "assets", "afc2")


def be32(b, o):
    return struct.unpack_from(">I", b, o)[0]


def put_be32(b, o, v):
    struct.pack_into(">I", b, o, v & 0xFFFFFFFF)


def resign_adhoc(data: bytes) -> bytes:
    b = bytearray(data)
    magic = struct.unpack_from("<I", b, 0)[0]
    if magic != 0xFEEDFACE:
        raise SystemExit("afcd: not a thin 32-bit Mach-O (0x%08x)" % magic)
    ncmds = struct.unpack_from("<I", b, 16)[0]
    p = 28
    sig = None
    for _ in range(ncmds):
        cmd, size = struct.unpack_from("<II", b, p)
        if cmd == 0x1D:  # LC_CODE_SIGNATURE
            sig = struct.unpack_from("<II", b, p + 8)
        p += size
    if not sig:
        raise SystemExit("afcd: no LC_CODE_SIGNATURE")
    start, size = sig
    if be32(b, start) != 0xFADE0CC0:
        raise SystemExit("afcd: no code signature superblob")
    length = be32(b, start + 4)
    count = be32(b, start + 8)
    entries = []
    directories = 0
    for i in range(count):
        typ = be32(b, start + 12 + i * 8)
        off = be32(b, start + 16 + i * 8)
        blob = start + off
        blen = be32(b, blob + 4)
        if typ == 0 or 0x1000 <= typ <= 0x1005:
            if be32(b, blob) != 0xFADE0C02:
                raise SystemExit("afcd: bad CodeDirectory magic")
            hash_off = be32(b, blob + 16)
            special = be32(b, blob + 24)
            slots = be32(b, blob + 28)
            limit = be32(b, blob + 32)
            hash_size = b[blob + 36]
            hash_type = b[blob + 37]
            page_exp = b[blob + 39]
            if be32(b, blob + 8) >= 0x20100:
                if b[blob + 44] != 0:
                    raise SystemExit("afcd: scatter layout unsupported")
            page = 1 << page_exp
            if slots != (limit + page - 1) // page:
                raise SystemExit("afcd: slot count mismatch")
            put_be32(b, blob + 12, be32(b, blob + 12) | 2)  # CS_ADHOC
            h = hashlib.sha1 if hash_type == 1 else hashlib.sha256
            if (hash_type, hash_size) not in ((1, 20), (2, 32)):
                raise SystemExit("afcd: unexpected hash type")
            for slot in range(slots):
                chunk = bytes(b[slot * page:min(limit, (slot + 1) * page)])
                digest = h(chunk).digest()
                b[blob + hash_off + slot * hash_size:blob + hash_off + (slot + 1) * hash_size] = digest
            directories += 1
        if typ != 0x10000:
            entries.append((typ, off))
    if not directories:
        raise SystemExit("afcd: no CodeDirectory")
    for i in range(count):
        t, o = entries[i] if i < len(entries) else (0, 0)
        put_be32(b, start + 12 + i * 8, t)
        put_be32(b, start + 16 + i * 8, o)
    put_be32(b, start + 8, len(entries))
    return bytes(b)


def main() -> int:
    os.makedirs(OUT, exist_ok=True)

    # 1) afc2d
    afcd = open(os.path.join(RFS, "afcd"), "rb").read()
    d = bytearray(afcd)
    for frm, to in ((b"/private/var/mobile/Media", b"/"), (b"com.apple.afcd", b"com.apple.afc2")):
        f = frm + b"\0"
        t = to + b"\0" + b"\0" * (len(f) - len(to) - 1)
        pos = 0
        found = 0
        while True:
            i = d.find(f, pos)
            if i < 0:
                break
            d[i:i + len(f)] = t
            pos = i + len(f)
            found += 1
        if not found:
            raise SystemExit("afcd: no %r" % frm)
    afc2d = resign_adhoc(bytes(d))
    open(os.path.join(OUT, "afc2d"), "wb").write(afc2d)
    print("afc2d: %d B, sha1 %s" % (len(afc2d), hashlib.sha1(afc2d).hexdigest()))

    # 2) launch job
    job = plistlib.loads(open(os.path.join(RFS, "com.apple.afcd.plist"), "rb").read())
    job["Label"] = "com.apple.afc2"
    job["MachServices"] = {"com.apple.afc2": True}
    job["ProgramArguments"] = ["/usr/libexec/afc2d"]
    job.pop("UserName", None)
    open(os.path.join(OUT, "com.apple.afc2.plist"), "wb").write(
        plistlib.dumps(job, fmt=plistlib.FMT_XML, sort_keys=False))
    print("com.apple.afc2.plist:", job)

    # 3) Services.plist from lockdownd's embedded XML + afc2 entry
    lockdownd = open(os.path.join(RFS, "lockdownd"), "rb").read()
    i = lockdownd.find(b"<?xml")
    blob = None
    while i >= 0:
        j = lockdownd.find(b"</plist>", i)
        if j < 0:
            break
        cand = lockdownd[i:j + len(b"</plist>")]
        try:
            pl = plistlib.loads(cand)
        except Exception:
            pl = None
        if isinstance(pl, dict) and "com.apple.afc" in pl:
            blob = cand
            services = pl
            break
        i = lockdownd.find(b"<?xml", j + 8)
    if blob is None:
        raise SystemExit("lockdownd: embedded services plist not found")
    entry = (b"\t<key>com.apple.afc2</key>\n\t<dict>\n"
             b"\t\t<key>AllowUnactivatedService</key>\n\t\t<true/>\n"
             b"\t\t<key>Label</key>\n\t\t<string>com.apple.afc2</string>\n"
             b"\t\t<key>XPCServiceName</key>\n\t\t<string>com.apple.afc2</string>\n"
             b"\t</dict>\n")
    marker = b"</dict>\n</plist>"
    k = blob.rfind(marker)
    if k < 0:
        raise SystemExit("lockdownd: unexpected plist tail")
    out = blob[:k] + entry + blob[k:]
    pl = plistlib.loads(out)
    assert "com.apple.afc" in pl and "com.apple.afc2" in pl and len(pl) == len(services) + 1
    open(os.path.join(OUT, "Services.plist"), "wb").write(out)
    print("Services.plist: %d services (+afc2), %d B" % (len(pl), len(out)))
    return 0


if __name__ == "__main__":
    sys.exit(main())
