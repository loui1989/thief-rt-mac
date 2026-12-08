#!/bin/bash
# Thief RT for Windows: builds the engine with MSYS2's UCRT64 toolchain and puts
# together the game folder's companion (win/: thief-runner.exe, its DLLs, rt/).
# Run in an MSYS2 UCRT64 shell from this folder:
#   RTGL1_DIR=/c/path/to/RayTracedGL1 bash setup-win.sh
# RTGL1_DIR: the RTGL1 checkout built with MSVC (Build/bin/RTGL1.dll, Build/shaders);
# NGX_DIR: the NVIDIA DLSS SDK (lib/Windows_x86_64/rel: nvngx_dlss.dll, nvngx_dlssd.dll);
# FFX_DIR: the folder holding ffx_fsr2_x64.dll and ffx_backend_vk_x64.dll (AMD FSR 2).
set -u
cd "$(dirname "$0")"
ROOT="$(pwd)"
JOBS="$(nproc 2>/dev/null || echo 8)"
mkdir -p logs deps-win
say() { echo "== $*"; }
fail() { echo "FAILED: $*"; exit 1; }
[ "${MSYSTEM:-}" = "UCRT64" ] || fail "run this in MSYS2's UCRT64 shell (MSYSTEM=UCRT64)"

SQ_TAG="v3.2"; OGG_TAG="v1.3.5"; VORBIS_TAG="v1.3.7"; RMLUI_TAG="6.3"; LUA_TAG="v5.4.7"

say "Packages"
pacman -S --needed --noconfirm git mingw-w64-ucrt-x86_64-gcc mingw-w64-ucrt-x86_64-cmake \
  mingw-w64-ucrt-x86_64-ninja mingw-w64-ucrt-x86_64-SDL2 mingw-w64-ucrt-x86_64-openal \
  mingw-w64-ucrt-x86_64-zlib mingw-w64-ucrt-x86_64-libpng mingw-w64-ucrt-x86_64-freetype \
  mingw-w64-ucrt-x86_64-ffmpeg mingw-w64-ucrt-x86_64-dlfcn mingw-w64-ucrt-x86_64-pkgconf \
  > logs/pacman.log 2>&1 || fail "pacman (logs/pacman.log)"

getsrc() {
  local dir="$ROOT/deps-win/$1"
  if [ ! -f "$dir/.tag" ] || [ "$(cat "$dir/.tag")" != "$3" ]; then
    rm -rf "$dir"
    git clone -q --depth 1 --branch "$3" "$2" "$dir" >> logs/deps-win.log 2>&1 || fail "downloading $1"
    echo "$3" > "$dir/.tag"
  fi
}
say "Sources"
getsrc squirrel https://github.com/albertodemichelis/squirrel.git "$SQ_TAG"
getsrc ogg https://github.com/xiph/ogg.git "$OGG_TAG"
getsrc vorbis https://github.com/xiph/vorbis.git "$VORBIS_TAG"
getsrc rmlui https://github.com/mikke89/RmlUi.git "$RMLUI_TAG"
getsrc lua https://github.com/lua/lua.git "$LUA_TAG"

RT_ARG=()
if [ -n "${RTGL1_DIR:-}" ] && [ -f "$RTGL1_DIR/Include/RTGL1/RTGL1.h" ]; then
  RT_ARG=(-DDARK_RTGL1_INCLUDE="$RTGL1_DIR/Include")
else
  echo "   (RTGL1_DIR not set: building without the path tracer)"
fi

say "Configuring"
cmake -S src -B build-win -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER=gcc -DCMAKE_CXX_COMPILER=g++ \
  -DCMAKE_POLICY_VERSION_MINIMUM=3.5 \
  -DDARK_SQUIRREL_SOURCE="$ROOT/deps-win/squirrel" -DDARK_OGG_SOURCE="$ROOT/deps-win/ogg" \
  -DDARK_VORBIS_SOURCE="$ROOT/deps-win/vorbis" -DDARK_RMLUI_SOURCE="$ROOT/deps-win/rmlui" \
  -DDARK_LUA_SOURCE="$ROOT/deps-win/lua" "${RT_ARG[@]}" > logs/configure-win.log 2>&1 ||
  fail "CMake configure (logs/configure-win.log)"

say "Building"
start=$(date +%s)
ninja -C build-win -j "$JOBS" -k 0 thief2 > logs/build-win.log 2>&1
rc=$?
grep -E "error:|FAILED:|undefined reference" logs/build-win.log | head -300 > logs/build-win-errors.txt
[ $rc -eq 0 ] || fail "build ($(grep -c 'error:' logs/build-win.log) errors, logs/build-win-errors.txt)"
say "Build OK in $(( $(date +%s) - start ))s"

# Steam Audio (traced sound: reverb from the level's own walls, sounds muffled behind
# them), from the copy in deps-vendor -- the same cut-down, patched source as the Mac's.
# Optional: without phonon.dll the game uses its own room reverb.
SA_TAR="$ROOT/deps-vendor/steamaudio-4.8.1-thief2.tar.gz"
PHONON_DLL="$ROOT/build-win/steamaudio/phonon.dll"
if [ -f "$SA_TAR" ]; then
  SA_SUM="$(sha1sum < "$SA_TAR" | cut -c1-16)"
  if [ ! -f "$PHONON_DLL" ] || [ "$(cat build-win/steamaudio.sum 2>/dev/null)" != "$SA_SUM" ]; then
    say "Building Steam Audio (a few minutes, once)"
    rm -rf build-win/steamaudio-src build-win/steamaudio
    mkdir -p build-win/steamaudio-src
    if tar xzf "$SA_TAR" -C build-win/steamaudio-src > logs/steamaudio-win.log 2>&1 &&
       cmake -S build-win/steamaudio-src/steamaudio -B build-win/steamaudio -G Ninja \
         -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER=gcc -DCMAKE_CXX_COMPILER=g++ >> logs/steamaudio-win.log 2>&1 &&
       ninja -C build-win/steamaudio -j "$JOBS" phonon >> logs/steamaudio-win.log 2>&1; then
      echo "$SA_SUM" > build-win/steamaudio.sum
    else
      rm -f "$PHONON_DLL"
      echo "   (Steam Audio did not build - see logs/steamaudio-win.log; the game's own sound is used)"
    fi
  fi
fi

say "Putting together win/"
OUT="$ROOT/win"
mkdir -p "$OUT/rt/bin" "$OUT/rt/shaders" "$OUT/logs"
cp -f build-win/thief-runner.exe "$OUT/"
# the DLLs it needs from MSYS2 (and theirs)
ldd "$OUT/thief-runner.exe" | awk '/\/ucrt64\// {print $3}' | sort -u | while read -r d; do cp -f "$d" "$OUT/"; done
# (loaded at run time: OpenAL Soft; SDL3 under MSYS2's SDL2, which is sdl2-compat)
for extra in libopenal-1.dll SDL3.dll; do [ -f "/ucrt64/bin/$extra" ] && cp -f "/ucrt64/bin/$extra" "$OUT/"; done
[ -f "$PHONON_DLL" ] && cp -f "$PHONON_DLL" "$OUT/"
if [ -n "${RTGL1_DIR:-}" ]; then
  cp -f "$RTGL1_DIR/Build/bin/RTGL1.dll" "$OUT/rt/bin/" 2>/dev/null || echo "   (no RTGL1.dll in $RTGL1_DIR/Build/bin)"
  cp -f "$RTGL1_DIR"/Build/shaders/*.spv "$OUT/rt/shaders/" 2>/dev/null
  # its data: the kit's ThiefRuntime (materials, glass masks, blue noise, ...)
  [ -d "$RTGL1_DIR/ThiefRuntime" ] && cp -rf "$RTGL1_DIR"/ThiefRuntime/* "$OUT/rt/"
  rm -rf "$OUT/rt/include"
fi
[ -d src/tools/rt_glass ] && mkdir -p "$OUT/rt/glass" && cp -f src/tools/rt_glass/*.png "$OUT/rt/glass/" 2>/dev/null
if [ -n "${NGX_DIR:-}" ]; then
  cp -f "$NGX_DIR"/lib/Windows_x86_64/rel/nvngx_dlss.dll "$NGX_DIR"/lib/Windows_x86_64/rel/nvngx_dlssd.dll "$OUT/rt/bin/" 2>/dev/null
fi
if [ -n "${FFX_DIR:-}" ]; then
  cp -f "$FFX_DIR"/ffx_fsr2_x64.dll "$FFX_DIR"/ffx_backend_vk_x64.dll "$OUT/rt/bin/" 2>/dev/null
fi
ls "$OUT/rt/bin"
say "Done: $OUT"
