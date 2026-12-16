#!/usr/bin/env bash
# Build Harald for local use: a container build with a dev stamp in every $VER cookie.
#
#   ./build.sh              build
#   ./build.sh --install    build and stage the install tree into ./install
#   ./build.sh --package    ...and make the archive build/Harald-<version>-<cpu>-<date>.lha
#                           (scripts/package.sh; BACKEND=off for a release)
#
# Knobs: CPU=68020|68040|68060 (default 68020, which runs on every machine Harald supports and
#        builds soft-float; the others use the FPU).
#        BACKEND=pistorm|serial|off: where the debug log goes (default pistorm, Emu68's
#        debug port; a release is built with off).
# Nothing here uploads to an Amiga.
set -euo pipefail

ROOT=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
cd "$ROOT"

STAMP="dev-$(date +%Y%m%d-%H%M%S)"
if git rev-parse --short HEAD >/dev/null 2>&1; then
	STAMP+="-g$(git rev-parse --short HEAD)"
	git diff --quiet HEAD 2>/dev/null || STAMP+="-dirty"
fi

CPU=${CPU:-68020}
FPU=hard
[ "$CPU" = 68020 ] && FPU=soft

BACKEND=${BACKEND:-pistorm}

export HARALD_CONFIGURE_ARGS="-DHARALD_BUILD_STAMP=${STAMP} -DM68K_CPU=${CPU} -DM68K_FPU=${FPU} -DEMU68_DEBUG_BACKEND=${BACKEND} ${HARALD_CONFIGURE_ARGS:-}"

case "${1:-}" in
	"")
		scripts/docker-build.sh
		;;
	--install)
		scripts/docker-build.sh
		scripts/docker-build.sh --target install
		;;
	--package)
		scripts/docker-build.sh
		scripts/docker-build.sh --target install
		scripts/package.sh
		;;
	*)
		echo "usage: ./build.sh [--install|--package]" >&2
		exit 2
		;;
esac
