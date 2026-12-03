#!/bin/bash
# FM4ever Setup's core tests on Linux: runs them with the repository files they read (repo/, our own files,
# no game data) in a scratch folder under /tmp, and keeps the whole output in setup-tests.log beside this script.
# Reads nothing of yours and writes nothing outside /tmp and this folder.
cd "$(dirname "$(readlink -f "$0")")" || exit 1
scratch="$(mktemp -d /tmp/fm4ever-setup-tests.XXXXXX)" || exit 1
{
  echo "FM4ever Setup core tests, $(date -Iseconds)"
  echo "system: $(uname -srm); $(grep -h '^PRETTY_NAME=' /etc/os-release 2>/dev/null)"
  echo "glibc: $(ldd --version 2>/dev/null | head -n 1)"
  ./fm4ever_setup_tests "$PWD/repo" "$scratch"
  echo "exit code: $?"
} 2>&1 | tee setup-tests.log
rm -rf -- "$scratch"
echo
echo "The results are in $PWD/setup-tests.log"
