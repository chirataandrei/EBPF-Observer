#!/usr/bin/env python3
"""Resolve the user stacks in observer output into function names.

The observer records each stack frame as (build ID, file offset), which
the kernel reads without the observer ever looking at /proc/PID/maps.
This script finds the ELF file with that build ID among the given files
and directories, turns the file offset into an address through the
file's program headers and asks addr2line for the function and line.

Usage: scripts/symbolize.py OUTPUT.json [--search PATH]...

PATH may be a file or a directory (searched recursively). By default
bazel-bin/ and the system library directories are searched.
Prints every latency_alert and every slowest_syscalls entry that has a
stack, one frame per line.
"""

import argparse
import json
import os
import shutil
import struct
import subprocess
import sys

DEFAULT_SEARCH = ["bazel-bin", "/lib/x86_64-linux-gnu",
                  "/lib/aarch64-linux-gnu", "/usr/lib/x86_64-linux-gnu",
                  "/usr/lib/aarch64-linux-gnu"]
PT_LOAD, PT_NOTE, NT_GNU_BUILD_ID = 1, 4, 3
CACHE = {}


def elf_info(path):
    """(build ID hex, [(p_offset, p_vaddr, p_filesz)]) of a 64-bit
    little-endian ELF file, or None."""
    try:
        with open(path, "rb") as f:
            hdr = f.read(64)
            if len(hdr) < 64 or hdr[:4] != b"\x7fELF" or hdr[4] != 2 \
                    or hdr[5] != 1:
                return None
            phoff, = struct.unpack_from("<Q", hdr, 0x20)
            phentsize, phnum = struct.unpack_from("<HH", hdr, 0x36)
            loads, build_id = [], None
            for i in range(phnum):
                f.seek(phoff + i * phentsize)
                ph = f.read(56)
                if len(ph) < 56:
                    break
                p_type, _, p_offset, p_vaddr, _, p_filesz = \
                    struct.unpack_from("<IIQQQQ", ph)
                if p_type == PT_LOAD:
                    loads.append((p_offset, p_vaddr, p_filesz))
                elif p_type == PT_NOTE and build_id is None:
                    f.seek(p_offset)
                    build_id = note_build_id(f.read(min(p_filesz, 4096)))
            return (build_id, loads) if build_id else None
    except OSError:
        return None


def note_build_id(data):
    pos = 0
    while pos + 12 <= len(data):
        namesz, descsz, ntype = struct.unpack_from("<III", data, pos)
        pos += 12
        name = data[pos:pos + namesz]
        pos += (namesz + 3) & ~3
        desc = data[pos:pos + descsz]
        pos += (descsz + 3) & ~3
        if ntype == NT_GNU_BUILD_ID and name.rstrip(b"\0") == b"GNU":
            return desc.hex()
    return None


def index(paths, wanted):
    """build ID (padded to 20 bytes, as the kernel reports it) -> file,
    for the wanted IDs. Stops as soon as all of them are found."""
    found = {}

    def add(path):
        info = elf_info(path)
        if info:
            bid = info[0].ljust(40, "0")[:40]
            if bid in wanted:
                found.setdefault(bid, (path, info[1]))
        return len(found) == len(wanted)

    for p in paths:
        p = os.path.realpath(p)
        if os.path.isfile(p):
            if add(p):
                break
        elif os.path.isdir(p):
            # Not following links: Bazel's trees are full of them.
            for root, dirs, files in os.walk(p):
                dirs[:] = [d for d in dirs if not d.endswith(".runfiles")]
                if any(add(os.path.join(root, n)) for n in files
                       if os.path.isfile(os.path.join(root, n)) and
                       not os.path.islink(os.path.join(root, n))):
                    return found
    return found


def addr2line_cmd():
    # binutils first: llvm-addr2line can take seconds just to start.
    for tool in ("addr2line", "llvm-addr2line"):
        if shutil.which(tool):
            return tool
    sys.exit("addr2line not found")


def symbolize(frames, files, tool):
    out = []
    for fr in frames:
        if "build_id" not in fr:
            out.append(f"{fr.get('ip', '?')}  (no build ID)")
            continue
        hit = files.get(fr["build_id"])
        off = int(fr["offset"], 16)
        if not hit:
            out.append(f"{fr['build_id'][:16]}+{off:#x}  (file not found)")
            continue
        path, loads = hit
        vaddr = next((off - o + v for o, v, sz in loads
                      if o <= off < o + sz), None)
        if vaddr is None:
            out.append(f"{os.path.basename(path)}+{off:#x}  (not mapped)")
            continue
        key = (path, vaddr)
        if key not in CACHE:
            CACHE[key] = subprocess.run(
                [tool, "-f", "-C", "-e", path, hex(vaddr)],
                capture_output=True, text=True, check=False).stdout
        lines = CACHE[key].split("\n")
        func = lines[0] if lines and lines[0] else "??"
        where = lines[1] if len(lines) > 1 else "??"
        out.append(f"{func} at {where}  ({os.path.basename(path)}"
                   f"+{off:#x})")
    return out


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("output", nargs="+", help="observer JSON output")
    ap.add_argument("--search", action="append", default=[],
                    help="ELF file or directory to look for build IDs")
    args = ap.parse_args()

    events = []
    for path in args.output:
        for line in open(path):
            if line.strip():
                events.append(json.loads(line))
    wanted = {fr["build_id"] for d in events
              for st in [d.get("stack", [])] +
              [s.get("stack", []) for s in d.get("slowest_syscalls", [])]
              for fr in st if "build_id" in fr}
    files = index(args.search + DEFAULT_SEARCH, wanted) if wanted else {}
    tool = addr2line_cmd()
    for d in events:
        items = []
        if d.get("event") == "latency_alert" and "stack" in d:
            items.append(("latency_alert", d, d["syscall"]))
        for s in d.get("slowest_syscalls", []):
            if "stack" in s:
                items.append(("slow", dict(s, pid=d["pid"]), s["name"]))
        for kind, e, name in items:
            print(f"{kind} pid {e['pid']} tid {e['tid']} {name} "
                  f"{e['duration_us'] / 1000:.3f} ms (blocked "
                  f"{e['blocked_us'] / 1000:.3f} ms, runnable "
                  f"{e['runnable_us'] / 1000:.3f} ms)")
            for i, s in enumerate(symbolize(e["stack"], files, tool)):
                print(f"  #{i} {s}")

if __name__ == "__main__":
    try:
        main()
    except BrokenPipeError:
        # Output cut short (| head): not an error.
        os.dup2(os.open(os.devnull, os.O_WRONLY), sys.stdout.fileno())
        sys.exit(0)
