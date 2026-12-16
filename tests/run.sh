#!/bin/sh
# SPDX-License-Identifier: MPL-2.0
# Harald's test suite (tests/README.md).
#
#   run.sh host [pytest options]    the logic tier and the code gates; no Amiga
#
# The suite builds on emu68-common's test harness, which the build installs to
# build/emu68-prefix/share/emu68-testing ($EMU68_TESTING names another place): build first
# (./build.sh). The first run creates tests/.venv from the harness's requirements. Every
# host run builds the native logic programs into tests/.host.
set -e
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/.." && pwd)
harness=${EMU68_TESTING:-$root/build/emu68-prefix/share/emu68-testing}
if [ ! -f "$harness/emu68test/plugin.py" ]; then
    echo "run.sh: no test harness in $harness: build first (./build.sh)" >&2
    exit 10
fi
venv="$here/.venv"
if [ ! -x "$venv/bin/python" ]; then
    python3 -m venv "$venv"
    "$venv/bin/pip" install -q -r "$harness/requirements.txt"
fi
export PYTHONPATH="$harness${PYTHONPATH:+:$PYTHONPATH}"
cd "$here"
# the harness looks for these beside a driver stack: Harald's own are named here
places="--build-dir=$root/build --install-dir=$root/install"
case "${1:-}" in
    host)
        shift
        cmake -S host -B .host -DCMAKE_BUILD_TYPE=None > .host.log 2>&1 || { cat .host.log >&2; exit 10; }
        cmake --build .host -j"$(nproc)" >> .host.log 2>&1 || { cat .host.log >&2; exit 10; }
        exec "$venv/bin/python" -m pytest $places logic gates "$@"
        ;;
    *)
        echo "usage: run.sh host [pytest options]" >&2
        exit 2
        ;;
esac
