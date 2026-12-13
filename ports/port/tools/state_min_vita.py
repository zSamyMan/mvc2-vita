"""The rollback's minimal save on the PS Vita (vita/net_state.c, ports/GEKKONET.md phase 7): the upstream's list of the
game variables a rollback must keep (state_min_upstream.txt, its port/naomi/state_min.c, made from traces of real
matches by its mtrace.py), found in this build's game program, as runs of the data and bss spans.

  state_min_vita.py NM ALL.o OBJECTS.rsp LIST.txt OUT.c [PROFILE.txt]

A name's id is the upstream's (its state_syms.py): FNV-1a of "KIND:MODULE:NAME#N", MODULE its object file's name,
N the how-manyth of that name in the module. An entry is "sym ID OFF LEN" (LEN bytes at OFF, hex, in the name), the
same with "nosum " before it (kept, left out of the upstream's sum: kept here too), or "skip sym ID" (never kept).
ALIASES gives the ids this build names otherwise. OUT.c holds the runs (kind, offset in its span, length), merged,
and OUT.txt every name with its place, to name a block the stress test finds different.

PROFILE.txt (state_profile_vita.txt: the debug menu's SAVE PROFILE, saveprofile.txt from the console) adds the 1 KB
blocks this build's play was seen writing: "spans DATA BSS", then "d OFF [FRAMES]" or "b OFF [FRAMES]". Kept only if
its spans are this build's (a block's place moves with the code).
"""
import os
import re
import subprocess
import sys

# ids of the upstream's list with no name here, matched by size and meaning
ALIASES = {
    0xEFF98B3C: "b:work:work_buff#0",   # 118784 bytes, the game's work buffer: the same size as ours
}

# names the upstream's list leaves out that the Vita's keeps whole: the pause menu's vertices, written as it is drawn
# (a frame run again as the pause comes or goes left the later frames' there, and the stress test told them apart)
EXTRA = ["d:pl_sw:pause_vtx#0"]


def parse(lines):
    for line in lines:
        f = line.split()
        if len(f) == 4:
            a, s, k, n = int(f[0], 16), int(f[1], 16), f[2], f[3]
        elif len(f) == 3:
            a, s, k, n = int(f[0], 16), None, f[1], f[2]
        else:
            continue
        if k in "dDbB" and not n.startswith((".", "$")):
            yield a, s, k.lower(), n


def nm(tool, args):
    return subprocess.run([tool, "-p", "-S"] + args, capture_output=True, text=True, check=True).stdout.splitlines()


def base(name):
    return re.sub(r"\.\d+$", "", name[1:] if name.startswith("_") else name)


def fnv(text):
    h = 2166136261
    for c in text.encode():
        h = ((h ^ c) * 16777619) & 0xFFFFFFFF
    return h


def names_of(tool, program, rsp):
    """the game's names in the spans: id -> (kind, offset in the span, size, key); the spans' sizes"""
    with open(rsp) as f:
        objects = [line.strip() for line in f if line.strip()]
    each = {}
    for line in nm(tool, ["-A", "@" + rsp]):
        path, _, rest = line.rpartition(":")
        each.setdefault(path, []).append(rest)
    owners = {}
    for path in objects:
        game = "_game.dir" in path.replace("\\", "/")
        module = re.sub(r"_host$", "", re.sub(r"(\.c)?\.(obj|o)$", "", os.path.basename(path)))
        for a, s, k, n in sorted(parse(each.get(path, [])), key=lambda x: x[0]):
            owners.setdefault((k, n), []).append((game, module))
    syms = list(parse(nm(tool, [program])))
    spans = {base(n): a for a, s, k, n in syms if base(n).startswith("span_")}
    names, sizes = {}, {}
    for kind, begin, end in (("d", "span_data_begin", "span_data_end"), ("b", "span_bss_begin", "span_bss_end")):
        lo, hi = spans[begin], spans[end]
        sizes[kind] = hi - lo
        mine = sorted((a, s, n) for a, s, k, n in syms if k == kind and lo <= a < hi)
        seen, ranks = {}, {}
        for i, (a, s, n) in enumerate(mine):
            k = seen.get(n, 0)
            seen[n] = k + 1
            own = owners.get((kind, n), [])
            if k >= len(own) or not own[k][0]:
                continue
            key = f"{own[k][1]}:{base(n)}"
            r = ranks.get(key, 0)
            ranks[key] = r + 1
            room = (mine[i + 1][0] if i + 1 < len(mine) else hi) - a
            size = min(s, room) if s is not None else room
            if size > 0:
                names[fnv(f"{kind}:{key}#{r}")] = (kind, a - lo, size, f"{key}#{r}")
    return names, sizes


def profile_of(path, sizes):
    if not path or not os.path.exists(path):
        return None
    with open(path) as f:
        lines = f.read().split("\n")
    head = lines[0].split()
    if len(head) != 3 or head[0] != "spans" or (int(head[1], 16), int(head[2], 16)) != (sizes["d"], sizes["b"]):
        print(f"state_min_vita: {path} is for other spans ({' '.join(head[1:])}): left out")
        return None
    blocks = []
    for line in lines[1:]:
        f_ = line.split()
        if len(f_) >= 2 and f_[0] in ("d", "b"):
            blocks.append((f_[0], int(f_[1], 16)))
    return blocks


def main(tool, program, rsp, listing, out, profile=None):
    names, sizes = names_of(tool, program, rsp)
    by_key = {v[3]: v for v in names.values()}
    for i, alias in ALIASES.items():
        kind, key = alias.split(":", 1)
        if key in by_key and by_key[key][0] == kind:
            names[i] = by_key[key]
    pieces = {"d": [], "b": []}
    found, missing, kept = set(), {}, 0
    with open(listing) as f:
        for line in f:
            f_ = line.split()
            if not f_ or f_[0] == "skip":
                continue
            if f_[0] == "nosum":
                f_ = f_[1:]
            if len(f_) != 4 or f_[0] != "sym":
                continue
            i, off, n = int(f_[1], 16), int(f_[2], 16), int(f_[3])
            if i not in names:
                missing[i] = missing.get(i, 0) + n
                continue
            kind, at, size, key = names[i]
            found.add(i)
            lo, hi = at + off, min(at + off + n, sizes[kind])
            if hi > lo:
                pieces[kind].append((lo, hi))
                kept += hi - lo
    for extra in EXTRA:
        kind, key = extra.split(":", 1)
        if key not in by_key or by_key[key][0] != kind:
            sys.exit(f"state_min_vita: {extra} is not in this program")
        _, at, size, _ = by_key[key]
        pieces[kind].append((at, at + size))
    blocks = profile_of(profile, sizes)
    if blocks is not None:
        for kind, at in blocks:
            hi = min(at + 1024, sizes[kind])
            if hi > at:
                pieces[kind].append((at, hi))
    runs = []
    for kind in ("d", "b"):
        for lo, hi in sorted(pieces[kind]):
            if runs and runs[-1][0] == kind and lo <= runs[-1][2]:
                runs[-1][2] = max(runs[-1][2], hi)
            else:
                runs.append([kind, lo, hi])
    total = sum(hi - lo for _, lo, hi in runs)
    with open(out, "w", newline="\n") as f:
        f.write("/* made by port/tools/state_min_vita.py from the upstream's minimal list: don't edit */\n")
        f.write("#include <stdint.h>\n\n")
        f.write("typedef struct {\n    uint8_t bss;\n    uint32_t off, len;\n} STATE_MIN_RUN;\n\n")
        f.write("const STATE_MIN_RUN state_min_runs[] = {\n")
        for kind, lo, hi in runs:
            f.write(f"    {{ {int(kind == 'b')}, 0x{lo:x}, 0x{hi - lo:x} }},\n")
        f.write("};\n")
        f.write(f"const unsigned state_min_nruns = {len(runs)};\n")
        f.write(f"const uint32_t state_min_spans[2] = {{ 0x{sizes['d']:x}, 0x{sizes['b']:x} }};  /* data, bss */\n")
        wb = by_key.get("work:work_buff#0")
        f.write(f"const uint32_t state_min_work_buff = 0x{wb[1] if wb and wb[0] == 'b' else 0:x};  /* the works' pool, "
                f"in the bss */\n")
        f.write(f"const unsigned state_min_missing = {len(missing)}, state_min_missing_bytes = {sum(missing.values())};\n")
    with open(re.sub(r"\.c$", ".txt", out), "w", newline="\n") as f:
        f.write(f"# {len(found)} of the list's names found, {len(missing)} not ({sum(missing.values())} bytes): "
                f"{' '.join('%08x' % i for i in sorted(missing))}\n")
        f.write(f"# {len(runs)} runs, {total} bytes (the list's pieces {kept}, "
                f"{len(blocks) if blocks is not None else 'no'} blocks of the profile)\n")
        for i, (kind, at, size, key) in sorted(names.items(), key=lambda x: (x[1][0], x[1][1])):
            f.write(f"{kind} {at:x} {size:x} {key}{' *' if i in found else ''}\n")
    print(f"state_min_vita: {len(found)} names of the minimal list found, {len(missing)} not "
          f"({sum(missing.values())} bytes); {len(blocks) if blocks is not None else 'no'} blocks of the profile; "
          f"{len(runs)} runs, {total} bytes")


main(*sys.argv[1:])
