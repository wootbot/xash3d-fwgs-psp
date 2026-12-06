#!/bin/sh
# msys-build.sh -- build the PSP port natively on Windows with pspdev-win (MSYS2-hosted pspdev)
#
# Usage (from the repository root, Git Bash or an MSYS2 shell):
#   scripts/psp/msys-build.sh configure [extra waf configure args]
#   scripts/psp/msys-build.sh build
#   scripts/psp/msys-build.sh all [extra waf configure args]   # configure + build
#   scripts/psp/msys-build.sh shell                            # shell with the toolchain on PATH
#   scripts/psp/msys-build.sh exec <command...>                # run a command in the repository root
#   scripts/psp/msys-build.sh hlsdk [hlsdk dir]                # build game PRXs (default: the main
#                                                              # worktree's reference/hlsdk-portable)
#
# Setup: install MSYS2 (https://www.msys2.org) with `pacman -S make python tar git`, and extract
# https://github.com/dmang-dev/pspdev-win releases (pspdev-win-15.2.0-v2.zip) anywhere. Rename the
# toolchain's bin/msys-2.0.dll (e.g. to msys-2.0.dll.bundled) so it uses MSYS2's: with two
# different MSYS runtimes, pipes between waf's python and psp-gcc never see EOF and configure hangs.
# The engine also links the psp-cfw-sdk package (libpspsystemctrl_user, libpspkubridge), which the
# bundle lacks and its psp-pacman can't install without MSYS2's libarchive: download
# psp-cfw-sdk-*-any.pkg.tar.gz from https://pspdev.github.io/psp-packages/ (file name in pspdev.db)
# and extract its psp/ and share/ folders into the toolchain root with MSYS2's tar.
#
# Environment:
#   PSPDEV     toolchain root (default: found from psp-gcc on PATH)
#   MSYS2_ROOT MSYS2 install (default: /c/msys64); the toolchain needs MSYS2's msys-2.0.dll,
#              so the script runs itself again under MSYS2's bash when started from Git Bash
#   PSP_OPTS   --psp= value (default: prx,660,HW; prx,660,NULL builds the headless engine)
#   BUILD_TYPE waf -T value (default: fast, like the old port; debug is -O0 and several times slower)
#   OUT        output directory (default: build-psp)
#   SRC        source tree to build (default: the repository root), e.g. an exported index
#
# $OUT is also the game root for PSPLink: put the game data into $OUT/valve, start
# `usbhostfs_pc -g` from inside $OUT (host0: = $OUT) and run `./xash.prx` from host0:/ in pspsh.
set -e

# Git Bash ships its own msys-2.0.dll, which doesn't mix with MSYS2's: run under MSYS2
if [ ! -x /usr/bin/pacman ]; then
	MSYS2_ROOT=${MSYS2_ROOT:-/c/msys64}
	if [ ! -x "$MSYS2_ROOT/usr/bin/bash.exe" ]; then
		echo "MSYS2 not found in $MSYS2_ROOT (set MSYS2_ROOT)" >&2
		exit 1
	fi
	# Git Bash's runtime hands an MSYS2 program only a few environment variables: pass ours
	# as arguments of MSYS2's env
	vars=
	for v in PSPDEV PSP_OPTS BUILD_TYPE OUT SRC; do
		eval "val=\${$v-}"
		[ -n "$val" ] && vars="$vars $v=$val"
	done
	# PATH= : Git Bash's tools need a different msys-2.0.dll
	# shellcheck disable=SC2086
	exec "$MSYS2_ROOT/usr/bin/env.exe" PATH=/usr/bin $vars /usr/bin/bash "$0" "$@"
fi

if [ -z "$PSPDEV" ]; then
	gcc_path=$(command -v psp-gcc || true)
	if [ -z "$gcc_path" ]; then
		echo "set PSPDEV to the pspdev-win toolchain root" >&2
		exit 1
	fi
	PSPDEV=$(dirname "$(dirname "$gcc_path")")
fi
PSPDEV=$(cygpath -u "$PSPDEV")
export PSPDEV
export PATH="$PSPDEV/bin:/usr/bin:$PATH"
# psp-config reports the path the toolchain was built in, not where it is: Makefiles that
# set PSPSDK from it get the right one from the command line instead
PSPSDK="$PSPDEV/psp/sdk"

PSP_OPTS=${PSP_OPTS:-prx,660,HW}
BUILD_TYPE=${BUILD_TYPE:-fast}
OUT=${OUT:-build-psp}

ROOT=$(git rev-parse --show-toplevel)
HLSDK_DEFAULT=$(git rev-parse --path-format=absolute --git-common-dir)/../reference/hlsdk-portable
if [ -n "$SRC" ]; then
	# no .git there: the version string (host_ver, the build number) gets the commit from
	# here (public/wscript)
	XASH_GIT_VERSION=$(git describe --dirty --always)
	XASH_GIT_BRANCH=$(git rev-parse --abbrev-ref HEAD)
	XASH_GIT_COMMIT_DATE=$(git log -1 --format=%ci)
	export XASH_GIT_VERSION XASH_GIT_BRANCH XASH_GIT_COMMIT_DATE
	ROOT=$(cygpath -u "$SRC")
fi
cd "$ROOT"

do_configure()
{
	python3 waf configure -T "$BUILD_TYPE" --psp="$PSP_OPTS" --prefix=/ "$@"
}

do_build()
{
	python3 waf build
	rm -rf build/psp-install
	python3 waf install --destdir="$ROOT/build/psp-install" >/dev/null
	# copy over, don't wipe: $OUT doubles as the game root served as host0: by usbhostfs
	# (game data in $OUT/valve, game PRXs from the hlsdk command)
	mkdir -p "$OUT"
	cp -r build/psp-install/. "$OUT/"
	# unstripped ELF for psp-addr2line / psp-gdb
	cp build/engine/xash "$OUT/xash.elf" 2>/dev/null || true
	python3 scripts/psp/check_stubs.py build/engine/xash_fixup
	echo "Output in $OUT/"
}

# hlsdk-portable psp-hl branch, Makefile.psp. The engine looks for game libraries with
# platform suffixes: dlls/hl_psp_mipsel.prx (from gamedll_linux "dlls/hl.so"), cl_dlls/client_psp_mipsel.prx
do_hlsdk()
{
	hlsdk=${1:-$HLSDK_DEFAULT}
	# clean copy of the tracked and untracked, non-ignored files, as a fresh checkout
	rm -rf build/hlsdk
	mkdir -p build/hlsdk
	git -C "$hlsdk" ls-files --cached --others --exclude-standard | (cd "$hlsdk" && tar -T - -cf -) | tar -xf - -C build/hlsdk
	make -C build/hlsdk -f Makefile.psp -j"$(nproc)" PSPSDK="$PSPSDK" >/dev/null
	for elf in build/server/server.elf build/client/client.elf; do
		python3 scripts/psp/check_stubs.py "build/hlsdk/$elf"
	done
	mkdir -p "$OUT/valve/dlls" "$OUT/valve/cl_dlls"
	cp build/hlsdk/build/server/server.prx "$OUT/valve/dlls/hl_psp_mipsel.prx"
	cp build/hlsdk/build/client/client.prx "$OUT/valve/cl_dlls/client_psp_mipsel.prx"
	cp build/hlsdk/build/server/server.elf "$OUT/server.elf"
	cp build/hlsdk/build/client/client.elf "$OUT/client.elf"
	echo "Game libraries in $OUT/valve/"
}

cmd=${1:-all}
[ $# -gt 0 ] && shift

case "$cmd" in
configure) do_configure "$@" ;;
build)     do_build ;;
all)       do_configure "$@"; do_build ;;
shell)     PSPSDK="$PSPSDK" bash -i ;;
exec)      sh -c "$*" ;;
hlsdk)     do_hlsdk "$@" ;;
*)         echo "unknown command: $cmd" >&2; exit 1 ;;
esac
