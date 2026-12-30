#!/usr/bin/env python3
"""Halo 3 for the original Xbox: the disc converter.

    converter_main.py                      the window (gui.py)
    converter_main.py --cli SOURCE [--console 128|64] [--cpu 733|933|1100|1400] [--iso OUT.iso]
                      [--folder OUT_DIR] [--work DIR] [--no-campaign] [--no-multiplayer] [--at-once N] [--jobs N]
                      [--maps a,b]
    converter_main.py --worker h3x_resources|h3x_resources64|h3x_animpack|h3x_order|h3x_sound|h3x_cubes|h3x_skybake ARGS...   (its own processes)
"""

import multiprocessing
import os
import sys

# (the tools' own imports, named here so that a frozen package carries them)
import argparse, array, bisect, collections, copy, csv, ctypes, fnmatch, functools, hashlib, io, json, math  # noqa: E401,F401
import multiprocessing.pool, queue, re, shutil, signal, struct, subprocess, tempfile, threading  # noqa: E401,F401
import time, traceback, types, zlib  # noqa: E401,F401


def sum_312(values, start=0, _sum=sum):
    """sum() as Python 3.12 and later do it: what a row of floats loses in the adding is kept and added at the end. The
    tools' numbers, and so the maps, are then the same whichever Python runs them."""
    values = values if type(values) in (list, tuple) else list(values)
    total = _sum(values, start)
    if not isinstance(total, float):
        return total
    rest, result, lost = iter(values), start, 0.0
    if type(start) is int:
        for value in rest:
            result = result + value
            if not isinstance(value, int):
                break
    if type(result) is not float:       # (numpy's: no float of Python's own, added plainly)
        return _sum(rest, result)
    for value in rest:
        if type(value) is float:
            now = result + value
            lost += (result - now) + value if abs(result) >= abs(value) else (value - now) + result
            result = now
        elif isinstance(value, int):
            result += float(value)
        else:                           # (numpy's floats, say: added plainly from there on)
            return _sum(rest, (result + lost if lost and math.isfinite(lost) else result) + value)
    return result + lost if lost and math.isfinite(lost) else result


if sys.version_info < (3, 12):      # (here, before anything else: the tools' own processes come through here too)
    import builtins
    builtins.sum = sum_312


def worker(tool, args):
    """Runs port/xbox/tools/<tool>.py's main() with args, imported as a module (not as __main__), so that its
    process pool's functions are found by name in the pool's processes, frozen or not. Its output goes to the file
    $H3X_WORKER_LOG names (a frozen windowed program has no standard output of its own)."""
    log_path = os.environ.get("H3X_WORKER_LOG")
    if log_path:
        sys.stdout = sys.stderr = open(log_path, "a", encoding="utf-8", errors="replace", buffering=1)
    else:
        if sys.stdout is None:
            sys.stdout = open(os.devnull, "w")
        if sys.stderr is None:
            sys.stderr = sys.stdout
    code = 0
    try:
        if hasattr(os, "nice"):     # (Windows: engine.WORKER_PRIORITY)
            os.nice(5)
        import engine
        if tool not in ("h3x_resources", "h3x_resources64", "h3x_animpack", "h3x_order", "h3x_sound", "h3x_cubes", "h3x_skybake"):
            raise SystemExit(f"no such tool: {tool}")
        # (h3x_resources64: tools64's h3x_resources.py and its modules, found first; the working folder stays
        # tools/, where the recipes' option files are; the pool's processes take this sys.path with them)
        folder = engine.TOOLS64 if tool == "h3x_resources64" else engine.TOOLS
        tool = "h3x_resources" if tool == "h3x_resources64" else tool
        if folder != engine.TOOLS:
            sys.path.insert(0, folder)
        os.chdir(engine.TOOLS)
        sys.argv = [os.path.join(folder, tool + ".py")] + list(args)
        module = __import__(tool)
        result = module.main()
        code = result if isinstance(result, int) else 0
    except SystemExit as e:
        if isinstance(e.code, str):
            print(e.code)
            code = 1
        else:
            code = e.code or 0
    except BaseException:
        traceback.print_exc()
        code = 1
    sys.stdout.flush()
    sys.exit(code)


class _Tee:
    def __init__(self, *outs):
        self.outs = outs

    def write(self, text):
        for out in self.outs:
            out.write(text)

    def flush(self):
        for out in self.outs:
            out.flush()


def cli(argv):
    import argparse
    import engine
    import recipes
    parser = argparse.ArgumentParser(prog="converter_main.py --cli")
    parser.add_argument("source", help="Halo 3 for Xbox 360: a disc image or a folder of its files")
    parser.add_argument("--console", type=int, choices=(128, 64), default=128)
    parser.add_argument("--cpu", type=int, choices=(733, 933, 1100, 1400), default=733)
    parser.add_argument("--iso")
    parser.add_argument("--folder")
    parser.add_argument("--work")
    parser.add_argument("--no-campaign", action="store_true")
    parser.add_argument("--no-multiplayer", action="store_true")
    parser.add_argument("--at-once", type=int, metavar="N",
                        help="maps converted at once (default: one for every two processors, as far as the memory goes)")
    parser.add_argument("--jobs", type=int, metavar="N",
                        help="processes for each map's own pools (default: the processors shared between the maps)")
    parser.add_argument("--maps", help="only these maps (tests): names separated by commas")
    parser.add_argument("--discard-work", action="store_true", help="delete the work folder at the end")
    parser.add_argument("--log", help="also write the messages to this file (the Windows program has no console)")
    options = parser.parse_args(argv)
    if options.log:
        log = open(options.log, "a", encoding="utf-8", errors="replace", buffering=1)
        sys.stdout = log if sys.stdout is None else _Tee(sys.stdout, log)
    if sys.stdout is None:
        sys.stdout = open(os.devnull, "w")
    job = engine.Job(options.source, console=options.console, cpu=options.cpu, campaign=not options.no_campaign,
                     multiplayer=not options.no_multiplayer, iso=options.iso, folder=options.folder, work=options.work,
                     keep_work=not options.discard_work, jobs=options.jobs, at_once=options.at_once)
    if options.maps:
        chosen = [m.strip() for m in options.maps.split(",") if m.strip()]
        unknown = [m for m in chosen if m not in recipes.NAMES]
        if unknown:
            sys.exit(f"unknown maps: {', '.join(unknown)}")
        job.maps = lambda: chosen

    last = [0.0]

    def report(event, **fields):
        import time as _time
        if event == "log":
            print(fields["text"], flush=True)
        elif event == "step":
            print(f"== {fields['text']}" + (f" ({fields['index']} of {fields['count']} done)" if fields["count"] else ""),
                  flush=True)
        elif event == "progress":
            if _time.time() - last[0] >= 60:
                last[0] = _time.time()
                print(f"   {fields['fraction'] * 100:.0f}%, about {engine.format_seconds(fields['seconds_left'])} left",
                      flush=True)
        elif event == "done":
            print(f"done in {engine.format_seconds(fields['seconds'])}: {', '.join(fields['outputs'])}", flush=True)
        elif event == "failed":
            print(f"FAILED: {fields['message']}", flush=True)

    converter = engine.Converter(job, report)
    return 0 if converter.run() is not None else 1


def main():
    multiprocessing.freeze_support()
    here = os.path.dirname(os.path.abspath(__file__))
    if here not in sys.path:
        sys.path.insert(0, here)
    if len(sys.argv) >= 3 and sys.argv[1] == "--worker":
        worker(sys.argv[2], sys.argv[3:])
    elif len(sys.argv) >= 2 and sys.argv[1] == "--cli":
        sys.exit(cli(sys.argv[2:]))
    elif len(sys.argv) >= 3 and sys.argv[1] == "--selftest":
        import gui
        gui.selftest(sys.argv[2], sys.argv[3] if len(sys.argv) > 3 else None)
    else:
        import gui
        gui.main()


if __name__ == "__main__":
    main()
