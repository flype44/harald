#!/usr/bin/env bash
# Build Harald inside the Amiga cross-toolchain container.
#
# No local m68k-amigaos toolchain is required: this runs the public image
# ghcr.io/rondoval/amiga-build-container (GCC 16.2 + NDK 3.2), which ships the
# cross-compiler at /opt/m68k-amigaos. The configure incantation and the image tag
# live HERE and nowhere else, so build.sh and CI stay in lock-step.
#
# Usage:
#   scripts/docker-build.sh                    # configure + build everything
#   scripts/docker-build.sh --target install   # ...stage the install() tree into the prefix
#   HARALD_CONFIGURE_ARGS="-DM68K_CPU=68020 -DM68K_FPU=soft" scripts/docker-build.sh
#
# Any arguments are forwarded to `cmake --build <build dir>`.
#
# Environment overrides:
#   HARALD_BUILD_IMAGE     Toolchain image tag
#   HARALD_CONFIGURE_ARGS  Extra args appended to the configure step
#   HARALD_BUILD_DIR       CMake build directory, relative to the workspace (default: build)
#   HARALD_INSTALL_DIR     Install prefix, relative to the workspace (default: install)
#   HARALD_EMU68_PREFIX    An installed Emu68Common to use instead of building the
#                          external/emu68-common submodule
#   HARALD_CONTAINER_RECIPE  A shell recipe to run in the image instead of the build (scripts/package.sh
#                          uses it for `lha`, which only the image has)
#   HARALD_MUI_SDK         The MUI SDK's include directory (libraries/mui.h), which the Prefs
#                          program is built against; default ../MUI5/SDK/MUI/C/include beside
#                          this checkout, or else the one the image carries. Absent: the Prefs
#                          program is left out, and the configure step says so.
set -euo pipefail

IMAGE=${HARALD_BUILD_IMAGE:-"ghcr.io/rondoval/amiga-build-container:gcc-v16.2"}
SCRIPT_DIR=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
ROOT=$(cd -- "${SCRIPT_DIR}/.." && pwd)

# emu68-common comes as the submodule external/emu68-common and is built here, into the
# build directory. HARALD_EMU68_PREFIX names an already installed Emu68Common instead.
EMU68_MOUNT=()
if [ -n "${HARALD_EMU68_PREFIX:-}" ]; then
	if [ ! -d "${HARALD_EMU68_PREFIX}/lib/cmake/Emu68Common" ]; then
		echo "no Emu68Common package under HARALD_EMU68_PREFIX=${HARALD_EMU68_PREFIX}" >&2
		exit 1
	fi
	EMU68_MOUNT=(-v "$(cd -- "${HARALD_EMU68_PREFIX}" && pwd):/emu68:ro" -e HARALD_EMU68_MOUNTED=1)
elif [ ! -f "${ROOT}/external/emu68-common/CMakeLists.txt" ]; then
	echo "external/emu68-common is empty: run git submodule update --init" >&2
	exit 1
fi

# The MUI SDK is mounted when it is there; the recipe falls back to the image's own.
MUI_SDK=${HARALD_MUI_SDK:-"${ROOT}/../MUI5/SDK/MUI/C/include"}
MUI_MOUNT=()
if [ -f "${MUI_SDK}/libraries/mui.h" ]; then
	MUI_MOUNT=(-v "$(cd -- "${MUI_SDK}" && pwd):/mui-sdk:ro")
fi

if ! command -v docker >/dev/null 2>&1; then
	echo "docker not found in PATH" >&2
	exit 1
fi

# Must contain no single quote. `sh -ec` runs it, so the first failing step aborts the
# build; "$@" is whatever the caller passed us, forwarded to `cmake --build`.
BUILD_RECIPE='
BD=${HARALD_BUILD_DIR:-build}
ID=/work/${HARALD_INSTALL_DIR:-install}

EP=/emu68
if [ -z "${HARALD_EMU68_MOUNTED:-}" ]; then
	EP=/work/$BD/emu68-prefix
	cmake -S external/emu68-common -B "$BD/emu68-common" \
		-DCMAKE_TOOLCHAIN_FILE=/work/cmake/toolchain.cmake \
		-DCMAKE_INSTALL_PREFIX="$EP" \
		${HARALD_CONFIGURE_ARGS:-}
	cmake --build "$BD/emu68-common" -j"$(nproc)" --target install
fi

MUI=
if [ -f /mui-sdk/libraries/mui.h ]; then
	MUI=/mui-sdk
elif [ -f "${MUI_INCLUDE_DIR:-}/libraries/mui.h" ]; then
	MUI=$MUI_INCLUDE_DIR
fi

cmake -S . -B "$BD" \
	-DCMAKE_TOOLCHAIN_FILE=cmake/toolchain.cmake \
	-DCMAKE_INSTALL_PREFIX="$ID" \
	-DCMAKE_PREFIX_PATH="$EP" \
	-DHARALD_MUI_SDK="$MUI" \
	${HARALD_CONFIGURE_ARGS:-}

cmake --build "$BD" -j"$(nproc)" "$@"
'

# Outputs are written back to the mounted workspace; -u keeps them host-owned.
# A build/ tree is tied to its path inside the container (/work): never configure it
# with a host cmake.
docker run --rm \
	-v "${ROOT}:/work" \
	"${EMU68_MOUNT[@]}" \
	"${MUI_MOUNT[@]}" \
	-w /work \
	-u "$(id -u):$(id -g)" \
	-e HOME=/tmp \
	-e LC_ALL=C \
	-e HARALD_CONFIGURE_ARGS \
	-e HARALD_BUILD_DIR \
	-e HARALD_INSTALL_DIR \
	"${IMAGE}" \
	sh -ec "${HARALD_CONTAINER_RECIPE:-${BUILD_RECIPE}}" sh "$@"
