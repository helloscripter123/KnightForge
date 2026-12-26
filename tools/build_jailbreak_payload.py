#!/usr/bin/env python3
"""Unpack the Cydia bootstrap (cache/Jailbreak/freeze.tar.gz) into a flat payload
plus manifest.tsv that the Windows emulator host uploads through it_agent.

Mirrors FirmwareKit's SystemEdits.installCydia for iOS 10 (major > 6: only
freeze.tar.gz, no Substrate / HTTPatch):
  * drop private/var/Keychains and patcyh files, strip patcyh from dpkg status
  * keep the bootstrap's symlinks (manifest L entries)
  * add .cydia_no_stash and the Cydia sources metadata.plist
Manifest lines are tab-separated:
  D <mode octal> <owner: 0 root | 1 mobile> <relpath>
  F <mode octal> <owner> <relpath> <size>
  L <target> <relpath>
"""
import os
import shutil
import sys
import tarfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
TAR = os.path.join(ROOT, "cache", "Jailbreak", "freeze.tar.gz")
OUT = os.path.join(ROOT, "cache", "Jailbreak", "payload")
FILES = os.path.join(OUT, "files")

EXCLUDED = ["private/var/Keychains"]
PATCYH = {
    "Library/MobileSubstrate/DynamicLibraries/patcyh.dylib",
    "Library/MobileSubstrate/DynamicLibraries/patcyh.plist",
    "usr/lib/libpatcyh.dylib",
    "private/var/lib/dpkg/info/com.saurik.patcyh.list",
    "private/var/lib/dpkg/info/com.saurik.patcyh.postrm",
    "private/var/lib/dpkg/info/com.saurik.patcyh.extrainst_",
}
SOURCES = [
    "http://apt.thebigboss.org/repofiles/cydia/",
    "http://modmyi.saurik.com/",
    "http://zodttd.saurik.com/repo/cydia/",
]
METADATA = """<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
\t<key>Sources</key>
\t<dict>
%s\t</dict>
\t<key>Version</key>
\t<integer>1</integer>
</dict>
</plist>
""" % "".join(
    "\t\t<key>deb:%s:stable</key>\n\t\t<dict>\n\t\t\t<key>Distribution</key>\n\t\t\t<string>stable</string>\n"
    "\t\t\t<key>Sections</key>\n\t\t\t<array>\n\t\t\t\t<string>main</string>\n\t\t\t</array>\n"
    "\t\t\t<key>Type</key>\n\t\t\t<string>deb</string>\n"
    "\t\t\t<key>URI</key>\n\t\t\t<string>%s</string>\n\t\t</dict>\n" % (u, u)
    for u in SOURCES
)


def norm(name: str) -> str:
    p = name[2:] if name.startswith("./") else name
    return p.rstrip("/")


def excluded(p: str) -> bool:
    if p in PATCYH:
        return True
    return any(p == e or p.startswith(e + "/") for e in EXCLUDED)


def owner_of(p: str) -> int:
    return 1 if p.startswith("private/var/mobile/") else 0


def strip_patcyh(text: str) -> str:
    kept = [s for s in text.split("\n\n") if not s.startswith("Package: com.saurik.patcyh\n")]
    return "\n\n".join(kept)


def main() -> int:
    if os.path.isdir(OUT):
        shutil.rmtree(OUT)
    os.makedirs(FILES)
    dirs = []   # (path, mode, owner)
    files = []  # (path, data, mode, owner)
    links = []  # (path, target)
    by_path = {}

    tar = tarfile.open(TAR, "r:gz")
    for m in tar.getmembers():
        p = norm(m.name)
        if not p or excluded(p):
            continue
        by_path[p] = m
        mode = m.mode & 0o7777
        if m.isdir():
            dirs.append((p, mode, owner_of(p)))
        elif m.issym():
            links.append((p, m.linkname))
        elif m.islnk():
            target = norm(m.linkname)
            data = tar.extractfile(by_path[target]).read()
            files.append((p, data, by_path[target].mode & 0o7777, owner_of(p)))
        elif m.isfile():
            data = tar.extractfile(m).read()
            if p in ("private/var/lib/dpkg/status", "private/var/lib/dpkg/available"):
                data = strip_patcyh(data.decode("utf-8", "replace")).encode("utf-8")
            files.append((p, data, mode, owner_of(p)))
        else:
            print("skipping special member", p, m.type)

    files.append((".cydia_no_stash", b"", 0o644, 0))
    files.append(("private/var/lib/cydia/metadata.plist", METADATA.encode("utf-8"), 0o644, 0))

    # Deterministic order: shallow dirs first, then files, then symlinks.
    dirs.sort(key=lambda x: (x[0].count("/"), x[0]))
    files.sort(key=lambda x: x[0])
    links.sort(key=lambda x: x[0])

    lines = []
    for p, mode, owner in dirs:
        lines.append("D\t%04o\t%d\t%s" % (mode, owner, p))
    for p, data, mode, owner in files:
        dst = os.path.join(FILES, *p.split("/"))
        os.makedirs(os.path.dirname(dst), exist_ok=True)
        with open(dst, "wb") as f:
            f.write(data)
        lines.append("F\t%04o\t%d\t%s\t%d" % (mode, owner, p, len(data)))
    for p, target in links:
        lines.append("L\t%s\t%s" % (target, p))

    with open(os.path.join(OUT, "manifest.tsv"), "w", encoding="utf-8", newline="\n") as f:
        f.write("\n".join(lines) + "\n")

    total = sum(len(d) for _, d, _, _ in files)
    print("payload: %d dirs, %d files (%d bytes), %d symlinks" % (len(dirs), len(files), total, len(links)))
    print("manifest:", os.path.join(OUT, "manifest.tsv"))
    return 0


if __name__ == "__main__":
    sys.exit(main())
