"""How many jobs a script runs at once by default.

    jobs = jobcount.default_jobs(per_job=700 << 20)

One job per logical core, fewer when the free memory (less `keep`, 1 GB by default) does not hold `per_job` bytes for
each; never fewer than 1, never more than `limit` when one is given.  The rule itself is setup's C, the one copy
FM4ever Setup builds with too (setup\\native\\fm4jobs.c: GameBuildJobs, InstallJobs): taken from the fm4native library
when there is one (FM4_NATIVE_LIB, else beside this file, else setup's build, out\\fm4\\setup), loaded only for the
call; else job_count_py, its Python twin.  FM4_NATIVE_PURE=1 takes the twin.  The table jobcount_cases.json pins both
(and the development scripts' own job count, which asks this file).  Stdlib only.

    python jobcount.py count [--per-job N] [--keep N] [--limit N] [--cores N] [--avail N|unknown]
                             prints the jobs at once (--cores / --avail: those instead of this PC's; limit 0: none)
    python jobcount.py selftest   the C (when found) and the twin against jobcount_cases.json; FM4_NATIVE_LIB set:
                                  the C is required
"""
import ctypes
import json
import os
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
VERSION = 1                     # fm4jobs.h FM4JOBS_VERSION
KEEP = 1 << 30                  # FM4JOBS_KEEP_BYTES: memory kept free for the rest of the PC
UNKNOWN = (1 << 64) - 1         # memory not measurable: no cap (UINT64_MAX in fm4jobs.c)
NATIVE_NAME = {"win32": "fm4native.dll", "darwin": "fm4native.dylib"}.get(sys.platform, "fm4native.so")


def cores():
    """Logical cores this process may use."""
    if hasattr(os, "process_cpu_count"):          # Python 3.13: honours the affinity mask
        n = os.process_cpu_count()
    elif hasattr(os, "sched_getaffinity"):
        n = len(os.sched_getaffinity(0))
    else:
        n = os.cpu_count()
    return max(1, n or 1)


def available_memory():
    """Bytes of physical memory free for new work (the file cache the system gives back included), or None."""
    if sys.platform == "win32":
        class MemoryStatusEx(ctypes.Structure):
            _fields_ = [("dwLength", ctypes.c_ulong), ("dwMemoryLoad", ctypes.c_ulong),
                        ("ullTotalPhys", ctypes.c_ulonglong), ("ullAvailPhys", ctypes.c_ulonglong),
                        ("ullTotalPageFile", ctypes.c_ulonglong), ("ullAvailPageFile", ctypes.c_ulonglong),
                        ("ullTotalVirtual", ctypes.c_ulonglong), ("ullAvailVirtual", ctypes.c_ulonglong),
                        ("ullAvailExtendedVirtual", ctypes.c_ulonglong)]
        m = MemoryStatusEx()
        m.dwLength = ctypes.sizeof(m)
        if ctypes.windll.kernel32.GlobalMemoryStatusEx(ctypes.byref(m)):
            return int(m.ullAvailPhys)
        return None
    try:
        with open("/proc/meminfo") as f:
            for line in f:
                if line.startswith("MemAvailable:"):
                    return int(line.split()[1]) * 1024
    except OSError:
        pass
    try:
        return os.sysconf("SC_AVPHYS_PAGES") * os.sysconf("SC_PAGE_SIZE")
    except (ValueError, OSError, AttributeError):
        return None


def job_count_py(n_cores, avail, per_job=0, keep=KEEP, limit=0):
    """fm4jobs_count's Python twin: every step as fm4jobs.c takes it (avail None: UNKNOWN; limit 0: none)."""
    avail = UNKNOWN if avail is None else avail
    n = max(1, n_cores)
    if per_job > 0:
        by_memory = (avail - keep) // per_job if avail > keep else 1
        n = min(n, max(1, by_memory))
    if limit > 0:
        n = min(n, limit)
    return n


def _native_paths():
    return [p for p in (os.environ.get("FM4_NATIVE_LIB"), HERE / NATIVE_NAME,
                        HERE.parents[1] / "out" / "fm4" / "setup" / NATIVE_NAME) if p]


def _open_native():
    """The first fm4native library with this version of the rule (ctypes), or None (none, or FM4_NATIVE_PURE).
    The caller lets it go (_free) after its calls, so a build of setup can replace it while a long script runs."""
    if os.environ.get("FM4_NATIVE_PURE"):
        return None
    for path in _native_paths():
        if not Path(path).is_file():
            continue
        try:
            lib = ctypes.CDLL(str(path))
        except OSError:
            continue
        try:
            lib.fm4jobs_version.restype = ctypes.c_int
            lib.fm4jobs_version.argtypes = []
            if lib.fm4jobs_version() == VERSION:
                lib.fm4jobs_count.restype = ctypes.c_int
                lib.fm4jobs_count.argtypes = [ctypes.c_int, ctypes.c_uint64, ctypes.c_uint64, ctypes.c_uint64,
                                              ctypes.c_int]
                lib.fm4jobs_keep_bytes.restype = ctypes.c_uint64
                lib.fm4jobs_keep_bytes.argtypes = []
                lib.fm4jobs_budget_memory.restype = ctypes.c_uint64
                lib.fm4jobs_budget_memory.argtypes = [ctypes.c_uint64]
                return lib
        except AttributeError:
            pass                                  # a library from before the rule
        _free(lib)
    return None


def job_count_native(n_cores, avail, per_job=0, keep=KEEP, limit=0):
    """fm4jobs_count from the fm4native library, or None (no library with it, or FM4_NATIVE_PURE)."""
    lib = _open_native()
    if lib is None:
        return None
    try:
        return lib.fm4jobs_count(max(-1, min(n_cores, 1 << 30)),
                                 UNKNOWN if avail is None else min(max(0, avail), UNKNOWN),
                                 min(max(0, per_job), UNKNOWN), min(max(0, keep), UNKNOWN),
                                 max(-1, min(limit, 1 << 30)))
    finally:
        _free(lib)


def _free(lib):
    import _ctypes
    try:
        if sys.platform == "win32":
            _ctypes.FreeLibrary(lib._handle)
        else:
            _ctypes.dlclose(lib._handle)
    except (OSError, AttributeError):
        pass


def job_count(n_cores, avail, per_job=0, keep=KEEP, limit=0):
    """Jobs at once for `n_cores` cores and `avail` bytes free (None: not measurable): the C, else its twin."""
    n = job_count_native(n_cores, avail, per_job, keep, limit)
    return job_count_py(n_cores, avail, per_job, keep, limit) if n is None else n


def default_jobs(per_job=0, keep=KEEP, limit=None):
    """Jobs at once on this PC: the cores, capped by free memory (`per_job` bytes each, `keep` left over) and by
    `limit` (None: no limit; 0 or less counts as 1)."""
    return job_count(cores(), available_memory() if per_job > 0 else None, int(per_job), int(keep),
                     0 if limit is None else max(1, int(limit)))


def selftest():
    cases = json.loads((HERE / "jobcount_cases.json").read_text(encoding="utf-8"))
    native_needed = bool(os.environ.get("FM4_NATIVE_LIB"))
    lib = _open_native()
    have_c = lib is not None
    bad = 0
    for row in cases["rows"]:
        args = (row["cores"], row["avail"], row["per_job"], row["keep"], row["limit"])
        got = {"python": job_count_py(*args)}
        if have_c:
            got["C"] = job_count_native(*args)
        for who, n in got.items():
            if n != row["jobs"]:
                bad += 1
                print(f"jobcount selftest: {who} gives {n}, the table {row['jobs']}: {row}")
    if have_c:
        try:
            if lib.fm4jobs_keep_bytes() != KEEP:
                bad += 1
                print(f"jobcount selftest: the C keeps {lib.fm4jobs_keep_bytes()} bytes free, the twin {KEEP}")
            for b in cases["budget"]:
                if lib.fm4jobs_budget_memory(b["avail"]) != b["memory"]:
                    bad += 1
                    print(f"jobcount selftest: budget memory {lib.fm4jobs_budget_memory(b['avail'])}: {b}")
        finally:
            _free(lib)
    # default_jobs' limit: None none, 0 one
    for limit, want in ((None, cores()), (0, 1), (-3, 1), (1, 1)):
        if default_jobs(limit=limit) != want:
            bad += 1
            print(f"jobcount selftest: default_jobs(limit={limit}) gives {default_jobs(limit=limit)}, not {want}")
    if native_needed and not have_c:
        print(f"jobcount selftest: {os.environ['FM4_NATIVE_LIB']} has no fm4jobs_count (version {VERSION})")
        return 1
    print(f"jobcount selftest: {len(cases['rows'])} cases, {'the C and ' if have_c else ''}the Python twin: "
          f"{'all agree' if not bad else f'{bad} wrong'}")
    return 1 if bad else 0


def main(argv):
    if argv[:1] == ["selftest"]:
        return selftest()
    if argv[:1] != ["count"]:
        print(__doc__.strip())
        return 2
    opts = {"--per-job": "0", "--keep": str(KEEP), "--limit": "0", "--cores": None, "--avail": None}
    rest = argv[1:]
    for i in range(0, len(rest), 2):
        if rest[i] not in opts or i + 1 >= len(rest):
            print(f"jobcount: unknown option or no value: {rest[i]}", file=sys.stderr)
            return 2
        opts[rest[i]] = rest[i + 1]
    per_job, keep, limit = int(opts["--per-job"]), int(opts["--keep"]), int(opts["--limit"])
    n_cores = cores() if opts["--cores"] is None else int(opts["--cores"])
    if opts["--avail"] is None:
        avail = available_memory() if per_job > 0 else None
    else:
        avail = None if opts["--avail"] == "unknown" else int(opts["--avail"])
    print(job_count(n_cores, avail, per_job, keep, limit))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
