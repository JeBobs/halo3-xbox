"""Several maps at once: what this computer has (processors, free memory), and the runner that keeps as many maps going
as it has room for.

A map gives its textures, skies, lightmaps, animations and pages to a pool of processes, but the steps between them keep one
busy, and its sound bank is made beside it. So a map is given two processors, which are one core's two threads on most
computers; where a core has one thread, three maps go on four cores. More maps at once is what makes a faster computer
faster."""

import os
import sys
import threading
import time

CORES_PER_MAP = 2
MOST_PROCESSES = 16     # of one map's pools (Windows waits for at most 61 at a time, and more bring nothing)


def processors():
    """The processors this program may use."""
    try:
        return max(1, len(os.sched_getaffinity(0)))
    except (AttributeError, OSError):       # (Windows, macOS)
        return max(1, os.cpu_count() or 1)


def _windows_cores():
    import ctypes
    kernel32, size = ctypes.windll.kernel32, ctypes.c_uint32(0)
    kernel32.GetLogicalProcessorInformation(None, ctypes.byref(size))
    data = ctypes.create_string_buffer(size.value)
    if not size.value or not kernel32.GetLogicalProcessorInformation(data, ctypes.byref(size)):
        return None
    step = 32 if ctypes.sizeof(ctypes.c_void_p) == 8 else 24    # (SYSTEM_LOGICAL_PROCESSOR_INFORMATION)
    at = ctypes.sizeof(ctypes.c_void_p)                         # (its Relationship: 0 is a core)
    return sum(data.raw[i + at:i + at + 4] == bytes(4) for i in range(0, size.value, step))


def _linux_cores():
    seen = set()
    for cpu in os.sched_getaffinity(0):
        with open(f"/sys/devices/system/cpu/cpu{cpu}/topology/thread_siblings_list", encoding="ascii") as f:
            seen.add(f.read().strip())
    return len(seen)


def _mac_cores():
    import subprocess
    return int(subprocess.run(["sysctl", "-n", "hw.physicalcpu"], stdout=subprocess.PIPE, check=True).stdout)


def cores():
    """The cores of this computer (a core may be two processors), as many as its processors where that cannot be found out."""
    try:
        found = _windows_cores() if sys.platform == "win32" else (
            _mac_cores() if sys.platform == "darwin" else _linux_cores())
    except Exception:
        found = None
    return min(found, processors()) if found else processors()


def _windows_memory():
    import ctypes

    class Status(ctypes.Structure):
        _fields_ = [("length", ctypes.c_uint32), ("load", ctypes.c_uint32)] + [
            (name, ctypes.c_uint64) for name in ("total", "free", "page_total", "page_free", "virtual_total",
                                                 "virtual_free", "extended")]

    status = Status()
    status.length = ctypes.sizeof(Status)
    if not ctypes.windll.kernel32.GlobalMemoryStatusEx(ctypes.byref(status)):
        return None
    return status.total >> 20, status.free >> 20


def _linux_memory():
    values = {}
    with open("/proc/meminfo", encoding="ascii", errors="replace") as f:
        for line in f:
            name, _, rest = line.partition(":")
            if name in ("MemTotal", "MemAvailable"):
                values[name] = int(rest.split()[0]) >> 10
    return values["MemTotal"], values["MemAvailable"]


def _mac_memory():
    import subprocess
    total = int(subprocess.run(["sysctl", "-n", "hw.memsize"], stdout=subprocess.PIPE, check=True).stdout) >> 20
    return total, total * 6 // 10       # (macOS gives no simple figure of what is free)


def memory():
    """(MB of memory, MB of it free), or None where that cannot be found out."""
    try:
        if sys.platform == "win32":
            return _windows_memory()
        return _mac_memory() if sys.platform == "darwin" else _linux_memory()
    except Exception:
        return None


def memory_for_maps():
    """The MB that the maps in work may use together: what is free, less some for the rest of the computer."""
    found = memory()
    if found is None:
        return None
    total, free = found
    return max(0, free - max(512, total // 10))


def maps_at_once(needs, threads=None, whole=None, room=None):
    """How many of the maps are converted at once at most if nobody says: one for every two processors, or three for every
    four cores if that is more, as far as the memory goes (Runner looks at that again before each map: this is with the
    smallest ones). needs: the MB of each map."""
    threads = processors() if threads is None else threads
    whole = cores() if whole is None else whole
    room = memory_for_maps() if room is None else room
    count = max(1, min(max(threads // CORES_PER_MAP, whole * 3 // 4), len(needs) or 1))
    if room is not None:
        smallest = sorted(needs)
        while count > 1 and sum(smallest[:count]) > room:
            count -= 1
    return count


def slowdown(count, threads=None, whole=None):
    """About how much longer a map takes beside count - 1 others than by itself: each wants 1.3 cores, and a core's second
    processor is worth 0.3 of one. (Measured with 2 cores of 2: two at once 1.0, four at once 2.)"""
    threads = processors() if threads is None else threads
    whole = cores() if whole is None else whole
    return max(1.0, count * 1.3 / (whole + 0.3 * (threads - whole)))


class Task:
    """A map to make. work(task) makes it, in a thread of its own."""

    def __init__(self, name, weight, memory_mb, work):
        self.name = name
        self.weight = weight            # the seconds it is expected to take
        self.memory = memory_mb
        self.work = work
        self.started = None
        self.company = False            # another map was being made at the same time
        self.alone = False              # (it failed beside others: made again with the computer to itself)
        self.error = None


class Runner:
    """Runs tasks, the longest first, at most `count` at once and no more than `room` MB of them.

    A map that fails while others are being made may only have run out of memory or disk space, so it gets a second try by
    itself after the others; a map that fails alone stops the run."""

    def __init__(self, tasks, count, room=None, cancelled=lambda: False, changed=lambda: None, log=lambda text: None):
        self.count = max(1, count)
        self.room = room
        self.cancelled = cancelled
        self.changed = changed
        self.log = log
        self.total = len(tasks)
        self.waiting = list(tasks) if self.count == 1 else sorted(tasks, key=lambda t: -t.weight)
        self.running = []
        self.finished = []
        self.failed = None
        self._turn = threading.Condition()

    def _next(self):
        """The task to start now, or None."""
        if self.failed is not None or self.cancelled() or not self.waiting:
            return None
        if not self.running:
            ordinary = [t for t in self.waiting if not t.alone]
            return (ordinary or self.waiting)[0]
        if len(self.running) >= self.count or any(t.alone for t in self.running):
            return None
        if self.room is None:
            return next((t for t in self.waiting if not t.alone), None)
        used, now = sum(t.memory for t in self.running), memory()
        for task in self.waiting:       # (the longest that fits beside those in work, by their needs and by what is free now)
            if not task.alone and used + task.memory <= self.room and (now is None or now[1] >= task.memory):
                return task
        return None

    def _work(self, task):
        try:
            task.work(task)
        except BaseException as e:      # (looked at in run())
            task.error = e
        with self._turn:
            self.running.remove(task)
            self.finished.append(task)
            self._turn.notify_all()

    def run(self):
        """Returns when every task is done, or raises the first error that counts."""
        settled = 0
        with self._turn:
            while True:
                while settled < len(self.finished):
                    task = self.finished[settled]
                    settled += 1
                    if task.error is None or self.cancelled():
                        continue
                    if task.company and not task.alone:
                        self.log(f"{task.name}: failed beside other maps ({_first_line(task.error)}); it is made again by "
                                 "itself after them")
                        task.alone, task.error, task.started = True, None, None
                        self.finished.remove(task)
                        settled -= 1
                        self.waiting.append(task)
                    elif self.failed is None:
                        self.failed = task.error
                task = self._next()
                while task is not None:
                    self.waiting.remove(task)
                    self.running.append(task)
                    if len(self.running) > 1:
                        for other in self.running:
                            other.company = True
                    task.started = time.time()
                    threading.Thread(target=self._work, args=(task,), daemon=True).start()
                    task = self._next()
                self.changed()
                if not self.running:
                    break
                self._turn.wait(1.0)
        if self.failed is not None:
            raise self.failed

    def seconds_left(self, rate):
        """About how long the tasks still take, each taking its weight * rate."""
        now = time.time()
        lanes = sorted(max(t.weight * rate - (now - (t.started or now)), t.weight * rate * 0.05) for t in list(self.running))
        lanes = ([0.0] * (self.count - len(lanes)) + lanes)[:max(self.count, 1)]
        end = max(lanes)
        for task in list(self.waiting):
            lanes.sort()
            lanes[0] += task.weight * rate
            end = max(end, lanes[0])
        return end


def _first_line(error):
    text = str(error).strip()
    return text.splitlines()[0] if text else error.__class__.__name__
