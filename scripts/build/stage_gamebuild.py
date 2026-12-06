"""Stages what FM4ever Setup builds the game
code with, next to it: <build>/gamebuild/

  bin/clang.exe, bin/lld-link.exe      the pinned compiler and linker (copies from Tools\\llvm)
  bin/rexglue.exe                      the code generator (GPL-2.0-or-later as a whole: its PowerPC
                                       disassembler is GNU binutils code)
  lib/clang/<version>/include/... Clang's own headers, only those the build
  read include/... the SDK's freestanding headers, only those the build
  read lib/rexruntime.lib the runtime's import library config/ our function
  map and hooks (fm4/config: the files codegen reads; stage_config)
  partition/<module>.json which file each function goes to (fm4/generated)
  fm4_game_slots.cpp the hook slots (scripts/build/hook_slots.py)
  expected.json the SHA-256 of the DLLs of this build version.txt FM4ever's
  version this kit is of (--version; setup never stamps game code from a
                                       kit of another version than the game)

The headers are the ones the dev build's compiler read (its dependency files in the work folders:
--work once per CPU level built, - the x86-64-v3 build reads more of Clang's headers), so
the kit is the minimum and complete. Only changed files are copied; files no longer staged are
removed (never the setup's own work folder, gamebuild/work). Stdlib only.

  python stage_gamebuild.py --dest DIR --work DIR [--work DIR ...] --llvm-bin DIR --clang-resource DIR
      --sdk-include DIR --runtime-lib FILE --codegen FILE --config DIR --generated DIR
      --slots FILE --expected FILE [--version X.Y.Z]
"""
import argparse
import filecmp
import json
import os
import pathlib
import shutil
import sys

MODULES = ('default', 'xmediafacade_default', 'speechfacade_default')
CONFIG = ('functions/default.toml', 'rexcrt.toml', 'hooks.toml')


def depfile_inputs(path):
    """The inputs of a clang -MD dependency file."""
    text = path.read_text(encoding='utf-8', errors='replace')
    text = text.replace('\\\r\n', ' ').replace('\\\n', ' ')
    body = text.split(': ', 1)[1] if ': ' in text else ''
    if '\\ ' not in body and '\\#' not in body and '$$' not in body:
        return body.split()                            # no escapes: the loop below gives the same list
    out, cur, i = [], '', 0
    while i < len(body):
        c = body[i]
        if c == '\\' and i + 1 < len(body) and body[i + 1] in ' #':
            cur += body[i + 1]
            i += 2
            continue
        if c == '$' and body[i + 1:i + 2] == '$':
            cur += '$'
            i += 2
            continue
        if c.isspace():
            if cur:
                out.append(cur)
            cur = ''
        else:
            cur += c
        i += 1
    if cur:
        out.append(cur)
    return out


VERSION_FILE = 'version.txt'


def write_version(dest, version):
    """version.txt (setup/core/src/game_version.cpp, ReadKitVersion): rewritten only when it changes. 1 if written."""
    if not version:
        return 0
    out = pathlib.Path(dest) / VERSION_FILE
    text = version + '\n'
    if out.is_file() and out.read_bytes() == text.encode('ascii'):
        return 0
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_bytes(text.encode('ascii'))
    return 1


ROOT = pathlib.Path(__file__).resolve().parents[2]


def stage_config(config, dest, cache_dir=None):
    """The CONFIG files of `config` into dest/config (stage_converter.stage_texts when `config` is this tree's fm4/config,
    else copied as they are). Returns the number written. `cache_dir`: a folder that never ships, for stage_texts' cache
    (<dest's name>.config-cache.json); None: no cache."""
    config = pathlib.Path(config).resolve()
    pairs = [(config / c, pathlib.Path(dest) / 'config' / c) for c in CONFIG]
    if config != ROOT / 'fm4' / 'config':
        n = 0
        for src, out in pairs:
            if not (out.is_file() and filecmp.cmp(src, out, shallow=False)):
                out.parent.mkdir(parents=True, exist_ok=True)
                shutil.copy2(src, out)
                n += 1
        return n
    sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
    import stage_converter
    if cache_dir is None:
        return stage_converter.stage_texts(pairs, pathlib.Path(dest), jobs=1, root=ROOT)
    # its cache (stage_converter.STAGE_CACHE's form), never in dest: dest ships whole
    cache_path = pathlib.Path(cache_dir) / (pathlib.Path(dest).name + '.config-cache.json')
    try:
        cache = json.loads(cache_path.read_text(encoding='utf-8'))
    except (OSError, ValueError):
        cache = {}
    n = stage_converter.stage_texts(pairs, pathlib.Path(dest), jobs=1, root=ROOT, cache=cache)
    text = json.dumps(cache, indent=0, sort_keys=True) + '\n'
    if not cache_path.is_file() or cache_path.read_text(encoding='utf-8') != text:
        cache_path.parent.mkdir(parents=True, exist_ok=True)
        cache_path.write_text(text, encoding='utf-8')
    return n


def same_staged(src, out):
    """Whether the staged copy `out` is `src`: the same size and modification time (copy2 keeps the time; the kit runs
    on every build, and reading the compiler and linker, 180 MB, each time was most of its time), else the bytes."""
    a, b = src.stat(), out.stat()
    if a.st_size != b.st_size:
        return False
    return a.st_mtime_ns == b.st_mtime_ns or filecmp.cmp(src, out, shallow=False)


def under(path, root):
    """path relative to root (case-insensitive on Windows), or None."""
    p = os.path.normcase(os.path.normpath(path))
    r = os.path.normcase(os.path.normpath(root))
    if p.startswith(r + os.sep):
        return os.path.relpath(os.path.normpath(path), os.path.normpath(root))
    return None


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    for name in ('dest', 'llvm-bin', 'clang-resource', 'sdk-include', 'runtime-lib', 'codegen',
                 'config', 'generated', 'slots', 'expected'):
        ap.add_argument('--' + name, required=True)
    ap.add_argument('--work', required=True, action='append')
    ap.add_argument('--version', help="FM4ever's version (fm4/CMakeLists.txt), written to version.txt")
    a = ap.parse_args()
    dest = pathlib.Path(a.dest)
    exe = '.exe' if os.name == 'nt' else ''
    files = {  # staged path -> source
        f'bin/clang{exe}': pathlib.Path(a.llvm_bin) / f'clang{exe}',
        f'bin/lld-link{exe}': pathlib.Path(a.llvm_bin) / f'lld-link{exe}',
        f'bin/rexglue{exe}': pathlib.Path(a.codegen),
        'lib/rexruntime.lib': pathlib.Path(a.runtime_lib),
        'fm4_game_slots.cpp': pathlib.Path(a.slots),
        'expected.json': pathlib.Path(a.expected),
    }
    for c in CONFIG:
        files[f'config/{c}'] = pathlib.Path(a.config) / c
    for m in MODULES:
        files[f'partition/{m}.json'] = pathlib.Path(a.generated) / m / 'codegen.partition.json'
    clang_inc = pathlib.Path(a.clang_resource) / 'include'
    version = pathlib.Path(a.clang_resource).name
    deps = set()
    for work in a.work:
        found = list(pathlib.Path(work).glob('*/*.d'))
        if not found:
            sys.exit('stage_gamebuild: no dependency files in ' + work + ' (build fm4_game first)')
        for d in found:
            deps.update(depfile_inputs(d))
    for dep in sorted(deps):
        rel = under(dep, clang_inc)
        if rel is not None:
            files[f'lib/clang/{version}/include/' + rel.replace(os.sep, '/')] = pathlib.Path(dep)
            continue
        rel = under(dep, a.sdk_include)
        if rel is not None:
            files['include/' + rel.replace(os.sep, '/')] = pathlib.Path(dep)
    missing = [str(s) for s in files.values() if not s.is_file()]
    if missing:
        sys.exit('stage_gamebuild: missing ' + ', '.join(missing))
    copied = stage_config(a.config, dest, cache_dir=dest.parent)   # dest's parent: the build folder
    for rel, src in files.items():
        if rel.startswith('config/'):
            continue                                   # stage_config's
        out = dest / rel
        if out.is_file() and same_staged(src, out):
            continue
        out.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(src, out)
        copied += 1
    written = write_version(dest, a.version)
    copied += written
    # Files staged before but not now (the setup's own work folder is not ours to touch).
    keep = {os.path.normcase(str(dest / rel)) for rel in files}
    if a.version:
        keep.add(os.path.normcase(str(dest / VERSION_FILE)))
    removed = 0
    if dest.is_dir():
        for p in sorted(dest.rglob('*'), reverse=True):
            if p.relative_to(dest).parts[0] == 'work':
                continue
            if p.is_file() and os.path.normcase(str(p)) not in keep:
                p.unlink()
                removed += 1
            elif p.is_dir() and not any(p.iterdir()):
                p.rmdir()
    size = sum((dest / rel).stat().st_size for rel in files)
    print(f'stage_gamebuild: {len(files) + (1 if a.version else 0)} files, {size / 2**20:.1f} MB '
          f'({copied} copied, {removed} removed)')


if __name__ == '__main__':
    main()
