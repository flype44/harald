#!/usr/bin/env bash
# Package the staged install tree (./install, from `./build.sh --install`) and dist/ into a
# local, date-stamped Amiga archive:
#
#   build/Harald-<version>-<cpu>[-<backend>]-<YYYYMMDD>.lha
#
# <version> is project(VERSION) in the top-level CMakeLists.txt, <cpu> the build's M68K_CPU
# (68040 gives 040), <backend> the debug log's backend, left out when it is off (a release).
# The archive holds one drawer, Harald/: the Installer script and its icon, Harald.readme,
# RELEASE-NOTES.md, LICENSE, the controllers' firmware with its licences (Firmware/), and the
# files in the drawers the Installer copies from.
#
#   ./build.sh --package    build, stage and package in one go
#   scripts/package.sh      package what ./install holds now
#
# Fails if a file the Installer needs is missing from ./install. Nothing is uploaded.
# lha is only in the build image, so the archiving step runs there (scripts/docker-build.sh).
set -euo pipefail

ROOT=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
cd "$ROOT"

INSTALL=install
BUILD=build
DRAWER=Harald

# What the Installer copies from, relative to ./install.
REQUIRED=(
	LIBS/harald.library
	C/Harald
	DEVS/Harald/Transports/btuart.device
	DEVS/Harald/Services/HaraldHID DEVS/Harald/Services/HaraldAgent DEVS/Harald/Services/HaraldAudio
	DEVS/AHI/harald.audio DEVS/AudioModes/HARALD
	Prefs/Harald Prefs/Harald.info
	Tools/HaraldAudioCX Tools/HaraldAudioCX.info
	SDK/FD/harald_lib.fd
	SDK/include/libraries/harald.h SDK/include/clib/harald_protos.h
	SDK/include/proto/harald.h SDK/include/inline/harald.h SDK/include/pragmas/harald_pragmas.h
	SDK/include/devices/hcitransport.h
)
# What comes from the source tree.
FROM_SOURCE=(dist/Install-Harald dist/Install-Harald.info dist/Harald.readme RELEASE-NOTES.md LICENSE)
# The controllers' firmware and its licences, from firmware/ into the archive's Firmware drawer.
FIRMWARE=(
	BCM4345C0.hcd BCM4345C5.hcd BCM43430A1.hcd BCM43430B0.hcd LICENCE.cypress
	rtl8761bu_fw.bin rtl8761bu_config.bin rtl8761cu_fw.bin rtl8761cu_config.bin
	rtl8761a_fw.bin rtl8761a_config.bin LICENCE.rtlwifi_firmware.txt
)

fail() {
	echo "package.sh: $*" >&2
	exit 1
}

missing=()
for file in "${REQUIRED[@]}"; do
	[ -f "$INSTALL/$file" ] || missing+=("$INSTALL/$file")
done
for file in "${FROM_SOURCE[@]}"; do
	[ -f "$file" ] || missing+=("$file")
done
for file in "${FIRMWARE[@]}"; do
	[ -f "firmware/$file" ] || missing+=("firmware/$file")
done
if [ ${#missing[@]} -gt 0 ]; then
	printf 'package.sh: missing, run ./build.sh --install first:\n' >&2
	printf '  %s\n' "${missing[@]}" >&2
	exit 1
fi

version=$(sed -n 's/^project(harald VERSION \([0-9][0-9.]*\).*/\1/p' CMakeLists.txt)
[ -n "$version" ] || fail "no project(VERSION) in CMakeLists.txt"

cache_value() {
	sed -n "s/^$1:[A-Z]*=//p" "$BUILD/CMakeCache.txt"
}
[ -f "$BUILD/CMakeCache.txt" ] || fail "no $BUILD/CMakeCache.txt: build first"
cpu=$(cache_value M68K_CPU)
backend=$(cache_value EMU68_DEBUG_BACKEND)
stamp=$(cache_value HARALD_BUILD_STAMP)
[ -n "$cpu" ] || fail "the build has no M68K_CPU"
cpu_tag=${cpu#68}

suffix=""
logline="off"
if [ "$backend" != off ]; then
	suffix="-$backend"
	logline="$backend (a debug build, not for release)"
	echo "package.sh: warning: this build logs to '$backend'; a release is built with BACKEND=off" >&2
fi
name="Harald-${version}-${cpu_tag}${suffix}-$(date +%Y%m%d)"
archive="$BUILD/$name.lha"

stage="$BUILD/package/$DRAWER"
rm -rf "$stage"
mkdir -p "$stage"
# Only what the list names: a file left in ./install by an older build does not ship.
for file in "${REQUIRED[@]}"; do
	mkdir -p "$stage/$(dirname "$file")"
	cp -a "$INSTALL/$file" "$stage/$file"
done
cp dist/Install-Harald dist/Install-Harald.info RELEASE-NOTES.md LICENSE "$stage/"
mkdir -p "$stage/Firmware"
for file in "${FIRMWARE[@]}"; do
	cp "firmware/$file" "$stage/Firmware/$file"
done
sed -e "s|@VERSION@|$version|g" -e "s|@CPU@|$cpu|g" -e "s|@LOGGING@|$logline|g" \
	-e "s|@STAMP@|${stamp:-release}|g" dist/Harald.readme > "$stage/Harald.readme"
rm -f "$archive"

# lha-ac, in the image; names go from UTF-8 to Latin-1 as AmigaOS wants them.
run_in_image() {
	HARALD_CONTAINER_RECIPE="$1" scripts/docker-build.sh
}
run_in_image "cd $BUILD/package && lha a --system-kanji-code=utf8 --archive-kanji-code=latin1 ../$name.lha $DRAWER >/dev/null"
[ -f "$archive" ] || fail "lha produced no $archive"

listing=$(run_in_image "lha l $BUILD/$name.lha")
printf '%s\n' "$listing"
for file in "${REQUIRED[@]}" "${FIRMWARE[@]/#/Firmware/}" Install-Harald Install-Harald.info Harald.readme RELEASE-NOTES.md LICENSE; do
	printf '%s\n' "$listing" | grep -q -- " $DRAWER/$file\$" || fail "$file is not in the archive"
done
echo "package.sh: $archive"
