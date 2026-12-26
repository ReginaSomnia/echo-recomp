#!/usr/bin/env bash
# Builds build/dist/EchoRecomp-<version>-windows-x64.zip from build/echo_recomp.exe. Run it inside MSYS2 CLANG64.
# Contains NO game code, assets, saves, keys, or echo_game.dll.
#   PYTHON  a Python 3 with pip, used to fetch the wheels and to unzip (default: python)
#   CURL    the curl to download with (default: curl)
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
VERSION="${1:-$(git -C "$ROOT" describe --tags --abbrev=0 2>/dev/null || echo v0.1.0)}"
# The version ends up in folder names that get deleted below
case "$VERSION" in
    "" | *[!A-Za-z0-9._-]*)
        echo "ERROR: version '$VERSION' can only have letters, digits, '.', '_' and '-'" >&2
        exit 1
        ;;
esac
BUILD_DIR="$ROOT/build"
DIST_DIR="$BUILD_DIR/dist"
NAME="EchoRecomp-${VERSION}-windows-x64"
OUT="$DIST_DIR/$NAME"
SHARE="$OUT/share/echo-recomp"
LIB="$OUT/lib"
LICENSES="$OUT/licenses"
DL_DIR="$DIST_DIR/downloads"
PYTHON="${PYTHON:-python}"
CURL="${CURL:-curl}"

# The Python users get, so they don't have to install one. From https://www.python.org/downloads/windows/
PY_EMBED_URL="https://www.python.org/ftp/python/3.14.11/python-3.14.11-embed-amd64.zip"
PY_EMBED_SHA256="52b9775fe08eb7344068fb2ea161482cd78fdccbbe921603271cd60aaaec5964"
PY_EMBED_TAG="3.14"

EXE="$BUILD_DIR/echo_recomp.exe"
IMPLIB="$BUILD_DIR/lib/libecho_recomp.dll.a"
if [ ! -f "$EXE" ] || [ ! -f "$IMPLIB" ]; then
    echo "ERROR: $EXE or $IMPLIB not found. Build echo_recomp first:"
    echo "  cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release && cmake --build build --target echo_recomp"
    exit 1
fi

echo "==> Preparing $OUT"
rm -rf "$OUT" "$OUT.zip"
mkdir -p "$SHARE/runtime/src" "$SHARE/pylibs" "$LIB" "$LICENSES" "$DL_DIR"

install -m 755 "$EXE" "$OUT/echo_recomp.exe"
# echo_game.dll is linked against this one on the user's PC
install -m 644 "$IMPLIB" "$LIB/libecho_recomp.dll.a"
install -m 644 "$ROOT/recomplauncher.json" "$OUT/recomplauncher.json"
install -m 644 "$ROOT/LICENSE" "$OUT/LICENSE"

# The generator scripts and minimal headers, same as the AppImage (no game files or generated C sources)
cp -a "$ROOT/tools" "$SHARE/tools"
rm -rf "$SHARE/tools/__pycache__" "$SHARE/tools/linux" "$SHARE/tools/windows" "$SHARE/tools/tests"
cp -a "$ROOT"/runtime/src/*.h "$SHARE/runtime/src/"
cp -a "$ROOT/CMakeLists.txt" "$SHARE/CMakeLists.txt"

echo "==> Bundling DLLs"
# Everything echo_recomp.exe loads from MSYS2 (SDL2, FFmpeg, the C++ library...) goes in lib/, so the exe is the only
# program at the top of the zip. Windows' own stay out, and so does the Vulkan loader: the one the GPU driver
# installed is the one that knows the driver.
bundle_dlls() {
    ntldd -R "$1" | awk '{ print $3 }' | tr '\\' '/' | while read -r dll; do
        unix_path="$(cygpath -u "$dll" 2>/dev/null || true)"
        case "$unix_path" in
            */vulkan-1.dll) ;;
            "$MINGW_PREFIX"/*)
                cp -L "$unix_path" "$LIB/"
                pacman -Qqo "$unix_path" >> "$DL_DIR/packages.txt"
                ;;
        esac
    done
}
: > "$DL_DIR/packages.txt"
bundle_dlls "$EXE"
# MSYS2's SDL2.dll is sdl2-compat: it loads SDL3.dll by name when it starts, so ntldd doesn't list it.
if [ -f "$MINGW_PREFIX/bin/SDL3.dll" ]; then
    cp -L "$MINGW_PREFIX/bin/SDL3.dll" "$LIB/"
    pacman -Qqo "$MINGW_PREFIX/bin/SDL3.dll" >> "$DL_DIR/packages.txt"
    bundle_dlls "$MINGW_PREFIX/bin/SDL3.dll"
fi
# Windows only loads the exe's DLLs from lib/ if they're listed in lib/lib.manifest (the exe's own manifest names it).
{
    printf '%s\n' '<?xml version="1.0" encoding="UTF-8" standalone="yes"?>' \
        '<assembly xmlns="urn:schemas-microsoft-com:asm.v1" manifestVersion="1.0">' \
        '  <assemblyIdentity type="win32" name="lib" version="1.0.0.0"/>'
    for dll in "$LIB"/*.dll; do
        printf '  <file name="%s"/>\n' "$(basename "$dll")"
    done
    printf '%s\n' '</assembly>'
} > "$LIB/lib.manifest"

echo "==> Collecting licenses"
# One folder per MSYS2 package a DLL came from, with the license files the package installs, and a list of all of
# them with version, license and home page for the ones that install none.
sort -u "$DL_DIR/packages.txt" | while read -r pkg; do
    short="${pkg#"$MINGW_PACKAGE_PREFIX"-}"
    LC_ALL=C pacman -Qi "$pkg" | awk -F' *: ' -v name="$short" '
        $1 == "Version" { version = $2 }
        $1 == "Licenses" { license = $2 }
        $1 == "URL" { url = $2 }
        END { printf "%s %s\n    license: %s\n    %s\n", name, version, license, url }' >> "$LICENSES/packages.txt"
    pacman -Qlq "$pkg" | grep "^$MINGW_PREFIX/share/licenses/.*[^/]\$" | while read -r file; do
        mkdir -p "$LICENSES/$short"
        cp -L "$file" "$LICENSES/$short/"
    done || true
done
# The libraries built into the exe itself (tools/setup.sh fetches them)
for dir in "$ROOT"/third_party/*/; do
    for file in "$dir"LICENSE* "$dir"COPYING* "$dir"LICENCE*; do
        [ -f "$file" ] || continue
        mkdir -p "$LICENSES/$(basename "$dir")"
        cp -L "$file" "$LICENSES/$(basename "$dir")/"
    done
done

echo "==> Bundling Python"
ZIP="$DL_DIR/$(basename "$PY_EMBED_URL")"
if [ ! -f "$ZIP" ]; then
    "$CURL" -fL --proto '=https' -o "$ZIP.part" "$PY_EMBED_URL"
    mv -f "$ZIP.part" "$ZIP"
fi
GOT="$(sha256sum "$ZIP" | cut -d' ' -f1)"
if [ "$GOT" != "$PY_EMBED_SHA256" ]; then
    rm -f "$ZIP"
    echo "ERROR: Python archive sha256 mismatch" >&2
    exit 1
fi
"$PYTHON" -m zipfile -e "$(cygpath -m "$ZIP")" "$(cygpath -m "$SHARE/python")"
# This Python only looks where its ._pth file says, not even in the folder of the script it runs: add the folder with
# unicorn and capstone, and the one with gen.py and the modules it imports.
printf '%s\n' "../pylibs" "../tools" >> "$(ls "$SHARE"/python/python3*._pth)"
mkdir -p "$LICENSES/python"
cp "$SHARE/python/LICENSE.txt" "$LICENSES/python/"

# unicorn and capstone come as wheels with their native library inside, so they work with any Python 3 for Windows.
# Do NOT bundle lz4: tools/nso.py falls back to pure-Python LZ4.
# wheels.txt pins each one to a version and sha256, so pip refuses any other file.
rm -rf "$DL_DIR/wheels"
"$PYTHON" -m pip download --quiet --no-deps --only-binary=:all: --require-hashes --platform win_amd64 \
    --python-version "$PY_EMBED_TAG" --implementation cp -d "$(cygpath -m "$DL_DIR/wheels")" \
    -r "$(cygpath -m "$ROOT/tools/windows/wheels.txt")"
for wheel in "$DL_DIR"/wheels/*.whl; do
    "$PYTHON" -m zipfile -e "$(cygpath -m "$wheel")" "$(cygpath -m "$SHARE/pylibs")"
done
for info in "$SHARE"/pylibs/*.dist-info; do
    name="$(basename "$info" | cut -d- -f1)"
    tr -d '\r' < "$info/METADATA" | awk '
        { split_at = index($0, ": "); key = substr($0, 1, split_at - 1); value = substr($0, split_at + 2) }
        split_at == 0 { exit }
        key == "Name" { name = value }
        key == "Version" { version = value }
        key == "Classifier" && value ~ /^License :: / { count = split(value, part, " :: "); license = part[count] }
        key == "Home-page" { url = value }
        key == "Project-URL" && value ~ /^Homepage, / { url = substr(value, 11) }
        END { printf "%s %s (Python package)\n    license: %s\n    %s\n", name, version, license, url }
    ' >> "$LICENSES/packages.txt"
    find "$info" -type f \( -iname 'LICEN[CS]E*' -o -iname 'COPYING*' \) | while read -r file; do
        mkdir -p "$LICENSES/$name"
        cp "$file" "$LICENSES/$name/"
    done
done
rm -rf "$SHARE"/pylibs/*.dist-info

echo "==> Zipping"
(cd "$DIST_DIR" && "$PYTHON" -c "import shutil, sys; shutil.make_archive(sys.argv[1], 'zip', '.', sys.argv[1])" "$NAME")
du -sh "$OUT"
ls -lh "$OUT.zip"
