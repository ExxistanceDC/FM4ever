"""Checks the game code built with setup's Linux plan (scripts\\build\\linux\\Build-LinuxSetup.ps1) against
what loads it, without a Linux machine:

  - every name a module leaves undefined is defined by the runtime (librexruntime.so) or by the C library FM4ever
    has loaded (the sysroot's libc.so.6 / libm.so.6): nothing else is there to bind it;
  - fm4_game.so exports every name FM4ever takes from it, and each facade exports its two entry points. FM4ever
    looks the names up itself at start (hook_slots.py --elf): with --map, the names are fm4_game.map's
    global ones, FM4ever must hold each (its lookup table) and leave no name undefined that its libraries don't define
    (nothing left for the system's loader to stop on). Without --map, FM4ever's undefined names (a build from before).

    python check_game_so.py --nm <llvm-nm> --exe <FM4ever> --runtime <librexruntime.so> --sysroot <dir> [--map <fm4_game.map>]
        <work> [<work> ...]

Stdlib only. Exit code 1 and the names when something is missing.
"""
import argparse
import pathlib
import subprocess
import sys

FACADES = ('fm4_XMediaFacade_default.so', 'fm4_SpeechFacade_default.so')
FACADE_EXPORTS = ('ReXModule_Register', 'ReXModule_GetImageInfo')


def symbols(nm, path, defined):
    flag = '--defined-only' if defined else '--undefined-only'
    out = subprocess.run([nm, '-D', flag, '--format=just-symbols', str(path)], capture_output=True, text=True, check=True)
    return {line.split('@')[0].strip() for line in out.stdout.splitlines() if line.strip()}


def weak_undefined(nm, path):
    out = subprocess.run([nm, '-D', '--undefined-only', str(path)], capture_output=True, text=True, check=True)
    return {line.split()[-1].split('@')[0] for line in out.stdout.splitlines() if line.split() and line.split()[0] == 'w'}


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('--nm', required=True)
    ap.add_argument('--exe', required=True)
    ap.add_argument('--runtime', required=True)
    ap.add_argument('--sysroot', required=True)
    ap.add_argument('--map')
    ap.add_argument('--readelf', help='llvm-readelf: with --map, FM4ever must not name fm4_game.so as needed')
    ap.add_argument('work', nargs='+')
    a = ap.parse_args()
    lib = pathlib.Path(a.sysroot) / 'usr' / 'lib'
    available = symbols(a.nm, a.runtime, True)
    for name in ('libc.so.6', 'libm.so.6'):
        available |= symbols(a.nm, lib / name, True)
    # What FM4ever needs from fm4_game.so: its undefined names that its other libraries don't define.
    others = set(available)
    for name in ('libstdc++.so.6', 'libgcc_s.so.1', 'ld-linux-x86-64.so.2'):
        if (lib / name).is_file():
            others |= symbols(a.nm, lib / name, True)
    exe_needs = symbols(a.nm, a.exe, False) - others - weak_undefined(a.nm, a.exe)
    bad = []
    if a.map:
        text = pathlib.Path(a.map).read_text(encoding='utf-8')
        body = text.split('global:', 1)[1].split('local:', 1)[0] if 'global:' in text else ''
        mapped = {n.strip().rstrip(';').strip() for n in body.split('\n') if n.strip().rstrip(';').strip()}
        if exe_needs:
            bad.append(f'{a.exe}: {len(exe_needs)} names left for the system\'s loader, e.g. {", ".join(sorted(exe_needs)[:8])}')
        exe_bytes = pathlib.Path(a.exe).read_bytes()
        unlisted = sorted(n for n in mapped if (n.encode() + b'\0') not in exe_bytes)
        if unlisted:
            bad.append(f'{a.exe}: {len(unlisted)} names of {a.map} not in its lookup table, e.g. {", ".join(unlisted[:8])}')
        if a.readelf:
            dyn = subprocess.run([a.readelf, '-d', a.exe], capture_output=True, text=True, check=True).stdout
            if any('NEEDED' in line and 'fm4_game.so' in line for line in dyn.splitlines()):
                bad.append(f'{a.exe}: still names fm4_game.so as a needed library')
        print(f'check_game_so: {a.exe} looks up {len(mapped)} names itself, {len(exe_needs)} left undefined')
        exe_needs = mapped
    for work in a.work:
        w = pathlib.Path(work)
        for so in ('fm4_game.so',) + FACADES:
            path = w / so
            if not path.is_file():
                bad.append(f'{path}: missing')
                continue
            unresolved = sorted(symbols(a.nm, path, False) - available - weak_undefined(a.nm, path))
            if unresolved:
                bad.append(f'{path}: {len(unresolved)} names nothing defines, e.g. {", ".join(unresolved[:8])}')
            exports = symbols(a.nm, path, True)
            if so == 'fm4_game.so':
                lacking = sorted(exe_needs - exports)
                if lacking:
                    bad.append(f'{path}: {len(lacking)} names FM4ever needs not exported, e.g. {", ".join(lacking[:8])}')
                print(f'check_game_so: {path}: {len(exports)} exports, FM4ever takes {len(exe_needs)} of them')
            else:
                lacking = [e for e in FACADE_EXPORTS if e not in exports]
                if lacking:
                    bad.append(f'{path}: no {", ".join(lacking)}')
    if bad:
        print('check_game_so: FAILED\n  ' + '\n  '.join(bad))
        return 1
    print('check_game_so: every undefined name has a definition; the exports are there')
    return 0


if __name__ == '__main__':
    sys.exit(main())
