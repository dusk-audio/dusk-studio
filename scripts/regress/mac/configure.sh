#!/usr/bin/env bash
# Configures a build tree on the Mac node with the libraries the disk image ships:
#   configure.sh <build folder> [cmake options...]
# scripts/build-macos-runtime-deps.sh builds them there, and again after it changed.
# $REGRESS_CONFIGURE brings the node's own toolchain flags.
set -euo pipefail

REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd)"
runtime="$HOME/tools/dusk-runtime"
recipe="$REPO/scripts/build-macos-runtime-deps.sh"
export PATH="$HOME/tools/dusk-build-tools/bin:$HOME/bin:$PATH"

wanted="$(shasum -a 256 <"$recipe" | cut -d' ' -f1)"
if [[ "$(cat "$runtime/.recipe" 2>/dev/null)" != "$wanted" ]]; then
    for folder in "$runtime" "$runtime.build"; do
        [[ ! -f "$folder/.dusk-macos-runtime-deps" ]] || rm -rf "$folder"
    done
    bash "$recipe" "$runtime" 4
    rm -rf "$runtime.build"
    echo "$wanted" >"$runtime/.recipe"
fi

build="$1"
shift
export PKG_CONFIG_LIBDIR="$runtime/lib/pkgconfig:$runtime/share/pkgconfig" PKG_CONFIG_PATH=
"$REGRESS_CONFIGURE" "$build" \
    -DCMAKE_PREFIX_PATH="$runtime;$HOME/tools/local" \
    -DSndFile_DIR="$runtime/lib/cmake/SndFile" \
    -DLAME_LIBRARY="$runtime/lib/libmp3lame.dylib" -DLAME_INCLUDE_DIR="$runtime/include" \
    -DDUSKSTUDIO_REQUIRE_LAME=ON -DDUSKSTUDIO_ENABLE_NATIVE_UI=ON -DDUSKSTUDIO_WITH_ACCESSKIT=ON \
    -DDUSKSTUDIO_NATIVE_CLAP=ON -DDUSKSTUDIO_NATIVE_LV2=ON -DDUSKSTUDIO_NATIVE_VST3=ON "$@"

# What a missing library would only turn off, and what the disk image links in.
for setting in 'DUSKSTUDIO_NATIVE_CLAP:BOOL=ON' 'DUSKSTUDIO_NATIVE_LV2:BOOL=ON' 'DUSKSTUDIO_NATIVE_VST3:BOOL=ON' \
              'DUSKSTUDIO_SODIUM_STATIC_LIBRARY:FILEPATH=.*/libsodium\.a' 'LibArchive_LIBRARY:FILEPATH=.*/libarchive\.a'; do
    grep -q "^$setting\$" "$build/CMakeCache.txt" || {
        echo "error: $build was not configured with $setting" >&2; exit 1; }
done
juce="$(sed -n 's/^JUCE_PATH:[^=]*=//p' "$build/CMakeCache.txt")"
release="$(sed -n 's/.*git clone --depth 1 --branch \([0-9.]*\) .*/\1/p' "$REPO/.github/workflows/release.yml" | sort -u)"
[[ "$(git -C "$juce" describe --tags --exact-match)" == "$release" ]] || {
    echo "error: $juce is not JUCE $release, which release.yml builds the disk image with" >&2; exit 1; }
