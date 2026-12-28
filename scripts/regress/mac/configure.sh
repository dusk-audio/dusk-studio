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
runtime_ready() {
    [[ -f "$runtime/.dusk-macos-runtime-deps" && "$(cat "$runtime/.recipe" 2>/dev/null)" == "$wanted" ]]
}
# The first install on the Air has no suffix. A different recipe must leave it
# intact: another checkout may be linking against it or running the app.
if ! runtime_ready; then
    runtime="$runtime-$wanted"
    mkdir -p "$HOME/tools"
    exec 9>>"$HOME/tools/.dusk-runtime.lock"
    perl -MFcntl=:flock -e 'open(my $fh, ">&=", 9) or die $!; flock($fh, LOCK_EX) or die $!'
    if ! runtime_ready; then
        for folder in "$runtime" "$runtime.build"; do
            [[ ! -f "$folder/.dusk-macos-runtime-deps" ]] || rm -rf "$folder"
        done
        bash "$recipe" "$runtime" 4
        rm -rf "$runtime.build"
        echo "$wanted" >"$runtime/.recipe"
    fi
    exec 9>&-
fi

build="$1"
shift
export PKG_CONFIG_LIBDIR="$runtime/lib/pkgconfig:$runtime/share/pkgconfig" PKG_CONFIG_PATH=
"$REGRESS_CONFIGURE" "$build" \
    -DCMAKE_BUILD_TYPE=Release \
    -U__pkg_config_checked_LILV -U__pkg_config_checked_SUIL -U__pkg_config_checked_LV2 \
    '-Upkgcfg_lib_LILV_*' '-Upkgcfg_lib_SUIL_*' \
    -DCMAKE_PREFIX_PATH="$runtime;$HOME/tools/local" \
    -DSndFile_DIR="$runtime/lib/cmake/SndFile" \
    -DLAME_LIBRARY="$runtime/lib/libmp3lame.dylib" -DLAME_INCLUDE_DIR="$runtime/include" \
    -DDUSKSTUDIO_REQUIRE_LAME=ON -DDUSKSTUDIO_ENABLE_NATIVE_UI=ON -DDUSKSTUDIO_WITH_ACCESSKIT=ON \
    -DDUSKSTUDIO_NATIVE_CLAP=ON -DDUSKSTUDIO_NATIVE_LV2=ON -DDUSKSTUDIO_NATIVE_VST3=ON -DDUSKSTUDIO_NATIVE_AU=ON "$@"

# What a missing library would only turn off, and what the disk image links in.
for setting in 'CMAKE_BUILD_TYPE:STRING=Release' 'DUSKSTUDIO_NATIVE_AU:BOOL=ON' \
              'DUSKSTUDIO_ENABLE_NATIVE_UI:BOOL=ON' 'DUSKSTUDIO_WITH_ACCESSKIT:BOOL=ON' 'DUSKSTUDIO_REQUIRE_LAME:BOOL=ON' \
              'DUSKSTUDIO_NATIVE_CLAP:BOOL=ON' 'DUSKSTUDIO_NATIVE_LV2:BOOL=ON' 'DUSKSTUDIO_NATIVE_VST3:BOOL=ON' \
              'DUSKSTUDIO_SODIUM_STATIC_LIBRARY:FILEPATH=.*/libsodium\.a' 'LibArchive_LIBRARY:FILEPATH=.*/libarchive\.a'; do
    grep -q "^$setting\$" "$build/CMakeCache.txt" || {
        echo "error: $build was not configured with $setting" >&2; exit 1; }
done
if grep -q '^CMAKE_CONFIGURATION_TYPES:[^=]*=.' "$build/CMakeCache.txt"; then
    echo "error: $build must use a generator with a single configuration" >&2
    exit 1
fi
cache_path() {
    local path
    path="$(sed -n "s/^$1:[^=]*=//p" "$build/CMakeCache.txt")"
    [[ "$path" == /* ]] || { echo "error: no resolved $1 in $build" >&2; return 1; }
    printf '%s\n' "$path"
}
[[ "$(cache_path CMAKE_HOME_DIRECTORY)" -ef "$REPO" ]] || {
    echo "error: wrong source directory in $build, expected $REPO" >&2; exit 1; }
[[ "$(cache_path DAF_SOURCE_DIR)" -ef "$REGRESS_DAF" ]] || {
    echo "error: wrong DAF directory in $build, expected $REGRESS_DAF" >&2; exit 1; }
workflow="$REPO/.github/workflows/release.yml"
juce="$(cache_path JUCE_SOURCE_DIR)"
release="$(sed -n 's/.*git clone --depth 1 --branch \([0-9.]*\) .*/\1/p' "$workflow" | sort -u)"
[[ -n "$release" && "$(git -C "$juce" describe --tags --exact-match)" == "$release" ]] || {
    echo "error: $juce is not JUCE $release, which release.yml builds the disk image with" >&2; exit 1; }
changes="$(git -C "$juce" status --porcelain --untracked-files=all)"
[[ -z "$changes" ]] || { echo "error: $juce has local changes" >&2; exit 1; }

sodium="$(cache_path DUSKSTUDIO_SODIUM_STATIC_LIBRARY)"
archive="$(cache_path LibArchive_LIBRARY)"
for library in "$sodium" "$archive"; do
    targets="$(otool -l "$library" | awk '$1 == "minos" {print $2}' | sort -u)"
    [[ "$targets" == 11.0 ]] || { echo "error: not all objects in $library target macOS 11.0" >&2; exit 1; }
done

# CMake can cache the headers and the archives from different installations.
sodium_headers="$(cache_path DUSKSTUDIO_SODIUM_INCLUDE_DIR)"
archive_headers="$(cache_path LibArchive_INCLUDE_DIR)"
sodium_version="$(awk '$1 == "SODIUM_VERSION:" {print $2}' "$workflow" | sort -u)"
archive_version="$(awk '$1 == "LIBARCHIVE_VERSION:" {print $2}' "$workflow" | sort -u)"
probe="$(mktemp -d "${TMPDIR:-/tmp}/dusk-versions.XXXXXX")"
trap 'rm -rf "$probe"' EXIT
clang -mmacosx-version-min=11.0 -I"$sodium_headers" -I"$archive_headers" \
    -x c - -x none "$sodium" "$archive" -lz -liconv -o "$probe/versions" <<'C'
#include <archive.h>
#include <sodium/version.h>
#include <stdio.h>
int main(void) {
    printf("%s %s %s %s\n", SODIUM_VERSION_STRING, sodium_version_string(),
           ARCHIVE_VERSION_ONLY_STRING, archive_version_string());
}
C
versions="$("$probe/versions")"
[[ "$versions" == "$sodium_version $sodium_version $archive_version libarchive $archive_version" ]] || {
    echo "error: expected libsodium $sodium_version and libarchive $archive_version, got $versions" >&2; exit 1; }
