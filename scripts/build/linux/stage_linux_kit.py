"""Stages the Linux game-code kit's files beside FM4ever-Setup (scripts\\build\\linux\\Build-LinuxSetup.ps1):
<dest> = the package's gamebuild/ (setup\\core\\src\\gamebuild.cpp, FindGameBuildKit on Linux).

    python stage_linux_kit.py --dest DIR --clang-include DIR --sdk-include DIR --config DIR --generated DIR
        --slots FILE --map FILE --expected FILE [--version X.Y.Z] <work folder> [<work folder> ...]

  lib/clang/<version>/include/...   Clang's own headers, only those the Linux plan's compiles read (the same files as
                                    Linux clang's; compared)
  include/...                       the SDK's freestanding headers, only those read
  config/                           our function map and hooks (fm4/config: the files the code generator reads;
                                    stage_gamebuild.stage_config)
  partition/<module>.json           which file each function goes to (fm4/generated)
  fm4_game_slots.cpp, fm4_game.map  the hook slots and the main module's exports (scripts/build/hook_slots.py --elf)
  expected.json                     the SHA-256s of the Linux plan's shared objects, both CPU levels
  version.txt                       FM4ever's version this kit is of (--version)

The headers come from the work folders' dependency files (a build with the Linux plan, both levels), so the kit is
the minimum and complete. bin/ (clang, lld, rexglue) and lib/libxml2.so.2 are the caller's. Stdlib only.
"""
import argparse
import os
import pathlib
import shutil
import sys

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1]))
from stage_gamebuild import depfile_inputs, under, write_version, stage_config, MODULES, CONFIG  # noqa: E402


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    for name in ('dest', 'clang-include', 'sdk-include', 'config', 'generated', 'slots', 'map', 'expected'):
        ap.add_argument('--' + name, required=True)
    ap.add_argument('--version', help="FM4ever's version (fm4/CMakeLists.txt), written to version.txt")
    ap.add_argument('work', nargs='+')
    a = ap.parse_args()
    dest = pathlib.Path(a.dest)
    version = pathlib.Path(a.clang_include).parent.name
    files = {
        'fm4_game_slots.cpp': pathlib.Path(a.slots),
        'fm4_game.map': pathlib.Path(a.map),
        'expected.json': pathlib.Path(a.expected),
    }
    for c in CONFIG:
        files[f'config/{c}'] = pathlib.Path(a.config) / c
    for m in MODULES:
        files[f'partition/{m}.json'] = pathlib.Path(a.generated) / m / 'codegen.partition.json'
    deps = set()
    for work in a.work:
        found = list(pathlib.Path(work).glob('*/*.d'))
        if not found:
            sys.exit('stage_linux_kit: no dependency files in ' + work)
        for d in found:
            deps.update(depfile_inputs(d))
    for dep in sorted(deps):
        rel = under(dep, a.clang_include)
        if rel is not None:
            files[f'lib/clang/{version}/include/' + rel.replace(os.sep, '/')] = pathlib.Path(dep)
            continue
        rel = under(dep, a.sdk_include)
        if rel is not None:
            files['include/' + rel.replace(os.sep, '/')] = pathlib.Path(dep)
    missing = [str(s) for s in files.values() if not s.is_file()]
    if missing:
        sys.exit('stage_linux_kit: missing ' + ', '.join(missing))
    stage_config(a.config, dest)
    for rel, src in files.items():
        if rel.startswith('config/'):
            continue                                   # stage_config's
        out = dest / rel
        out.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(src, out)
    write_version(dest, a.version)
    size = sum((dest / rel).stat().st_size for rel in files)
    headers = sum(1 for rel in files if rel.startswith(('include/', 'lib/clang/')))
    print(f'stage_linux_kit: {len(files)} files ({headers} headers), {size / 2**20:.1f} MB')


if __name__ == '__main__':
    main()
