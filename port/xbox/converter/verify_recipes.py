#!/usr/bin/env python3
"""Converts maps with the converter's engine, one at a time, and compares each map and bank with a reference
(the files of a disc that was tested), then deletes it: a check that the recipes give the tested discs' bytes.

    verify_recipes.py SOURCE WORK --console 128|64 [--ref-iso DISC.iso] [--ref-dir DIR ...] [--maps a,b] [--jobs N]

A reference file is looked for in --ref-dir folders (maps/<map>.map, <map>.map, <map>.h3s) first, then in
--ref-iso. Prints one line a map: same/DIFFERS, sizes and times; writes WORK/verify-<console>.txt."""

import argparse
import hashlib
import os
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import engine        # noqa: E402
import iso_get       # noqa: E402
import recipes       # noqa: E402


def digest_of(data, retail_header):
    data = bytearray(data)
    if data[:4] == b"head" and data[engine.RETAIL_DIGEST_AT:engine.RETAIL_DIGEST_AT + 4] != engine.RETAIL_DIGEST_MAGIC \
            and retail_header is not None and not any(data[engine.RETAIL_DIGEST_AT:0x2FFC]):
        data[engine.RETAIL_DIGEST_AT:engine.RETAIL_DIGEST_AT + 4 + 0x3C] = engine.RETAIL_DIGEST_MAGIC + retail_header[0x330:0x36C]
    return hashlib.sha1(bytes(data)).hexdigest()


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("source")
    parser.add_argument("work")
    parser.add_argument("--console", type=int, default=128)
    parser.add_argument("--ref-iso")
    parser.add_argument("--ref-dir", action="append", default=[])
    parser.add_argument("--maps")
    parser.add_argument("--jobs", type=int, default=4)
    parser.add_argument("--keep", action="store_true", help="keep the converted files")
    options = parser.parse_args()
    job = engine.Job(options.source, console=options.console, iso=os.path.join(options.work, "unused.iso"),
                     work=options.work, jobs=options.jobs, at_once=1)
    maps = options.maps.split(",") if options.maps else job.maps()
    lines = []

    def say(text):
        print(text, flush=True)
        lines.append(text)
        with open(os.path.join(options.work, f"verify-{options.console}.txt"), "w") as f:
            f.write("\n".join(lines) + "\n")

    def report(event, **fields):
        if event == "log":
            print("   " + fields["text"], flush=True)

    os.makedirs(options.work, exist_ok=True)
    c = engine.Converter(job, report)
    for folder in (c.retail_dir, c.maps_dir, c.banks_dir, c.logs_dir):
        os.makedirs(folder, exist_ok=True)
    c.prepare_libraries()
    import disc_source
    disc = disc_source.Disc(options.source)
    salt = os.path.join(options.work, "salt.bin")
    with open(salt, "wb") as f:
        import xex_salt
        f.write(xex_salt.read_salt(disc.read("default.xex")))
    c.prepare_libraries()
    for m in recipes.SHARED_MAPS:
        c._extract(disc, m)
    ref_iso = None
    if options.ref_iso:
        with open(options.ref_iso, "rb") as f:
            ref_iso = {p.lower(): (pos, size) for p, pos, size in iso_get.entries(f)[1]}

    def reference(name):
        for d in options.ref_dir:
            for candidate in (os.path.join(d, "maps", name), os.path.join(d, name)):
                if os.path.exists(candidate):
                    with open(candidate, "rb") as f:
                        return f.read(), candidate
        if ref_iso and f"maps/{name}" in ref_iso:
            pos, size = ref_iso[f"maps/{name}"]
            with open(options.ref_iso, "rb") as f:
                f.seek(pos)
                return f.read(size), f"{options.ref_iso}:maps/{name}"
        return None, None

    say(f"# verify {options.console} MB, {len(maps)} maps, jobs {options.jobs}, {time.strftime('%F %T')}")
    for m in maps:
        with disc.open(f"maps/{m}.map") as r:
            retail_header = r.read(0x3000)
        start = time.time()
        made = c._convert_map(disc, m, salt)
        map_seconds = time.time() - start
        if made:
            c._keep_retail_digest(disc, m)
        start = time.time()
        c._make_bank(disc, m)
        bank_seconds = time.time() - start
        if m not in recipes.SHARED_MAPS:
            engine._remove(os.path.join(c.retail_dir, f"{m}.map"))
        for kind, path in (("map", os.path.join(c.maps_dir, f"{m}.map")), ("bank", os.path.join(c.banks_dir, f"{m}.h3s")),
                           ("cubes", os.path.join(c.banks_dir, f"{m}.h3c"))):
            with open(path, "rb") as f:
                ours = f.read()
            ref, where = reference(os.path.basename(path))
            if ref is None:
                verdict = "no reference"
            else:
                a = digest_of(ours, retail_header) if kind == "map" else hashlib.sha1(ours).hexdigest()
                b = digest_of(ref, retail_header) if kind == "map" else hashlib.sha1(ref).hexdigest()
                verdict = "same" if a == b else f"DIFFERS (ours {len(ours)}, reference {len(ref)} bytes)"
            seconds = map_seconds if kind == "map" else bank_seconds   # (the cubes are made with the bank)
            say(f"{m} {kind}: {verdict}; {len(ours)} bytes; {seconds:.0f} s; ref {where}")
            if not options.keep and verdict == "same":
                os.remove(path)
                engine._remove(path + ".json")
    say(f"# done {time.strftime('%F %T')}")


if __name__ == "__main__":
    main()
