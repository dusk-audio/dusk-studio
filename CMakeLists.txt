cmake_minimum_required(VERSION 3.22)

# macOS deployment target. Must be set BEFORE project() so the C/C++
# compiler probes pick it up and the resulting binary's
# LC_BUILD_VERSION reflects it (Gatekeeper rejects apps with no
# LSMinimumSystemVersion or with a target older than the running OS
# claims). 11.0 (Big Sur) covers every Mac released since 2013 with
# a supported macOS upgrade path, matches the JUCE 8 minimum, and
# avoids the Catalina notarization headaches.
if(APPLE AND NOT DEFINED CMAKE_OSX_DEPLOYMENT_TARGET)
    set(CMAKE_OSX_DEPLOYMENT_TARGET "11.0" CACHE STRING "macOS deployment target")
endif()

# Version is sourced from the top-level VERSION file so packaging
# scripts (tarball, deb/rpm, MSI, DMG) and AppStream metadata see the
# same value as the binary. scripts/bump-version.sh writes both
# VERSION and the AppStream <release> entry; do NOT edit the project()
# version literal here.
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/VERSION" DUSKSTUDIO_VERSION_RAW)
string(STRIP "${DUSKSTUDIO_VERSION_RAW}" DUSKSTUDIO_VERSION)
# A bump must re-run configure, or an incremental build keeps the old version
# string in the binary and the AppStream/CPack metadata.
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS VERSION)
project(DuskStudio VERSION ${DUSKSTUDIO_VERSION} LANGUAGES C CXX)

if(APPLE)
    enable_language(OBJCXX)
endif()

option(DUSKSTUDIO_BUILD_TESTS "Build Dusk Studio unit tests with Catch2" OFF)

# Native CLAP host (src/engine/clap/) is available on Linux, macOS, and
# Windows. Default ON there, OFF elsewhere; it can be forced off to test the
# feature-gated path.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux" OR APPLE OR WIN32)
    option(DUSKSTUDIO_NATIVE_CLAP "Build the native CLAP plugin host (Linux/macOS/Windows)" ON)
else()
    set(DUSKSTUDIO_NATIVE_CLAP OFF)
endif()

# Native Audio Unit host. The implementation is an AudioComponent/AudioUnit
# host and Cocoa view factory, so it exists only on macOS.
if(APPLE)
    option(DUSKSTUDIO_NATIVE_AU "Build the native Audio Unit plugin host (macOS)" ON)
else()
    set(DUSKSTUDIO_NATIVE_AU OFF)
endif()

# Native LV2 host (src/engine/lv2/) via lilv + suil (both ISC). On Linux it
# remains optional when the development libraries are absent. On macOS CI
# explicitly requests it, so a missing requested dependency must fail configure.
# The pkg_check_modules IMPORTED_TARGETs are linked further down.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux" OR APPLE)
    find_package(PkgConfig QUIET)
    if(PkgConfig_FOUND)
        # GLOBAL so the imported targets are visible in the tests/ subdirectory too.
        pkg_check_modules(LILV IMPORTED_TARGET GLOBAL lilv-0)
        pkg_check_modules(SUIL IMPORTED_TARGET GLOBAL suil-0)
        pkg_check_modules(LV2  IMPORTED_TARGET GLOBAL lv2)
        if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
            # 0.3.48 is what Ubuntu 22.04 ships and the oldest spa the backend
            # is known to compile against (src/engine/pipewire/ defines the one
            # newer flag it wants when the header lacks it).
            pkg_check_modules(PIPEWIRE IMPORTED_TARGET GLOBAL libpipewire-0.3>=0.3.48)
        endif()
    endif()
    option(DUSKSTUDIO_REQUIRE_NATIVE_LV2
           "Fail the configure when the native LV2 host deps are missing" OFF)
    if(APPLE)
        # The default follows the dev libs, as on Linux, so a Mac without them
        # still configures. An EXPLICIT -DDUSKSTUDIO_NATIVE_LV2=ON with them
        # missing (what CI passes) stays a configure error - a green build with
        # the format silently OFF is not verification.
        set(DUSKSTUDIO_LV2_DEPS_FOUND OFF)
        if(LILV_FOUND AND SUIL_FOUND AND LV2_FOUND)
            set(DUSKSTUDIO_LV2_DEPS_FOUND ON)
        endif()
        option(DUSKSTUDIO_NATIVE_LV2
               "Build the native LV2 plugin host (Linux/macOS, needs lilv/suil/lv2)"
               ${DUSKSTUDIO_LV2_DEPS_FOUND})
        if(DUSKSTUDIO_NATIVE_LV2 AND NOT DUSKSTUDIO_LV2_DEPS_FOUND)
            message(FATAL_ERROR
                "Native LV2 host was explicitly requested, but lilv/suil/lv2 were not all found")
        elseif(NOT DUSKSTUDIO_LV2_DEPS_FOUND)
            message(STATUS "Native LV2 host: lilv/suil/lv2 not all found - disabled")
        endif()
    elseif(LILV_FOUND AND SUIL_FOUND AND LV2_FOUND)
        option(DUSKSTUDIO_NATIVE_LV2
               "Build the native LV2 plugin host (Linux/macOS, needs lilv/suil/lv2)" ON)
    else()
        # CI and release builds pass -DDUSKSTUDIO_REQUIRE_NATIVE_LV2=ON so a
        # runner missing the lilv/suil packages fails the configure instead of
        # silently shipping a build without the native LV2 host.
        if(DUSKSTUDIO_REQUIRE_NATIVE_LV2)
            message(FATAL_ERROR "Native LV2 host required but lilv/suil/lv2 dev packages were not all found")
        endif()
        set(DUSKSTUDIO_NATIVE_LV2 OFF)
        message(STATUS "Native LV2 host: lilv/suil/lv2 not all found - disabled")
    endif()
else()
    set(DUSKSTUDIO_NATIVE_LV2 OFF)
endif()

# Native PipeWire backend (src/engine/pipewire/, sources added further down).
# PipeWire is the primary Linux audio path, so CI and release builds pass
# -DDUSKSTUDIO_REQUIRE_PIPEWIRE=ON: a runner without libpipewire-0.3-dev then
# fails the configure instead of quietly producing an ALSA-only binary.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    option(DUSKSTUDIO_REQUIRE_PIPEWIRE
           "Fail the configure when the native PipeWire backend deps are missing" OFF)
    if(PIPEWIRE_FOUND)
        message(STATUS "Native PipeWire backend: libpipewire-0.3 ${PIPEWIRE_VERSION} found - enabled")
    elseif(DUSKSTUDIO_REQUIRE_PIPEWIRE)
        message(FATAL_ERROR
            "Native PipeWire backend required but libpipewire-0.3 >= 0.3.48 was not found - install libpipewire-0.3-dev")
    else()
        message(STATUS "Native PipeWire backend: libpipewire-0.3 >= 0.3.48 not found - disabled, ALSA only")
    endif()
endif()

# Native VST3 host — Steinberg SDK hosting subset from the Dusk-owned mirror
# (external/vst3sdk submodule, tag dusk-vst3sdk-v1; see DUSK-MIRROR.md there).
# GPL-3.0 arm of the SDK's dual license — see LICENSES.txt.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux" OR APPLE OR WIN32)
    set(DUSKSTUDIO_VST3_SDK_PRESENT OFF)
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/external/vst3sdk/pluginterfaces/base/funknown.cpp")
        set(DUSKSTUDIO_VST3_SDK_PRESENT ON)
    endif()
    if(APPLE OR WIN32)
        # Same rule as the LV2 gate above: default follows the submodule, an
        # explicit request without it is fatal.
        option(DUSKSTUDIO_NATIVE_VST3 "Build the native VST3 plugin host (Linux/macOS/Windows)"
               ${DUSKSTUDIO_VST3_SDK_PRESENT})
        if(DUSKSTUDIO_NATIVE_VST3 AND NOT DUSKSTUDIO_VST3_SDK_PRESENT)
            message(FATAL_ERROR
                "Native VST3 host was explicitly requested, but external/vst3sdk is missing "
                "(run: git submodule update --init external/vst3sdk)")
        elseif(NOT DUSKSTUDIO_VST3_SDK_PRESENT)
            message(STATUS "Native VST3 host: external/vst3sdk submodule missing - disabled "
                           "(git submodule update --init external/vst3sdk)")
        endif()
    elseif(DUSKSTUDIO_VST3_SDK_PRESENT)
        option(DUSKSTUDIO_NATIVE_VST3 "Build the native VST3 plugin host (Linux/macOS/Windows)" ON)
    else()
        set(DUSKSTUDIO_NATIVE_VST3 OFF)
        message(STATUS "Native VST3 host: external/vst3sdk submodule missing - disabled "
                       "(git submodule update --init external/vst3sdk)")
    endif()
else()
    set(DUSKSTUDIO_NATIVE_VST3 OFF)
endif()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# MSVC C runtime: static (/MT) for the whole tree. Vendored sfizz forces
# the static runtime on itself (cmake/SfizzConfig.cmake), so DuskStudio +
# JUCE must match or the link fails with LNK2038 "RuntimeLibrary mismatch
# (MT_StaticRelease vs MD_DynamicRelease)". Static also makes the MSI
# self-contained — no vc_redist dependency on the target machine. Relies
# on CMP0091=NEW (guaranteed by cmake_minimum_required 3.22).
if(MSVC)
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
    # Source text and string literals must not depend on the Windows code page.
    add_compile_options("$<$<COMPILE_LANGUAGE:CXX>:/utf-8>")
endif()

include(cmake/DuskAccessKit.cmake)

# What a native window offers assistive technology (src/ui/a11y). Without
# AccessKit the bridge builds as a stub that publishes nothing.
add_library(dusk_a11y STATIC
    src/ui/a11y/AccessibilityRegistry.cpp
    src/ui/a11y/AccessibilityBridge.cpp)
target_compile_features(dusk_a11y PUBLIC cxx_std_17)
target_compile_options(dusk_a11y PRIVATE
    $<$<COMPILE_LANG_AND_ID:CXX,GNU,Clang,AppleClang>:-Wall;-Wextra;-Wshadow;-Wfloat-equal>)
if(DUSKSTUDIO_WITH_ACCESSKIT)
    target_sources(dusk_a11y PRIVATE src/ui/a11y/AccessKitTree.cpp)
    if(APPLE)
        target_sources(dusk_a11y PRIVATE src/ui/a11y/AccessKitAdapterMac.cpp)
    elseif(WIN32)
        target_sources(dusk_a11y PRIVATE src/ui/a11y/AccessKitAdapterWindows.cpp)
        target_link_libraries(dusk_a11y PRIVATE comctl32)
        target_compile_definitions(dusk_a11y PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
    else()
        target_sources(dusk_a11y PRIVATE src/ui/a11y/AccessKitAdapterUnix.cpp)
        target_link_libraries(dusk_a11y PRIVATE xcb)
    endif()
    target_link_libraries(dusk_a11y PUBLIC dusk_accesskit)
endif()

# Emit compile_commands.json so clangd / editor tooling resolves JUCE +
# donor include paths. Symlink it to the repo root once (see
# scripts/dev.sh) and clangd picks it up automatically.
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# Use ccache when present — caches object files across rebuilds so a
# touched header doesn't force a full sfizz/absl/JUCE recompile. No-op
# when ccache isn't installed.
find_program(DUSKSTUDIO_CCACHE ccache)
if(DUSKSTUDIO_CCACHE)
    set(CMAKE_CXX_COMPILER_LAUNCHER "${DUSKSTUDIO_CCACHE}")
    set(CMAKE_C_COMPILER_LAUNCHER   "${DUSKSTUDIO_CCACHE}")
    message(STATUS "ccache enabled: ${DUSKSTUDIO_CCACHE}")
endif()

# JUCE path resolution. Per-OS defaults so a developer toggling between
# Mac (upstream JUCE) and Linux (plugdata-team JUCE-wayland fork, required
# for the wayland-juce8 features) doesn't have to pass -DJUCE_PATH each time.
# Priority:
#   1. -DJUCE_PATH (explicit override)
#   2. Linux: sibling ../JUCE-wayland (wayland fork)
#   3. Any OS: sibling ../JUCE (upstream)
#   4. external/JUCE submodule
# The wayland fork has its own XEmbed + addDefaultFormatsToManager API that
# Dusk Studio's source assumes on Linux; see [src/engine/JuceCompat.h](src/engine/JuceCompat.h)
# for the API-split shim.
#
# A relative -DJUCE_PATH, -DDUSK_PLUGINS_PATH or -DDAF_PATH
# is made absolute against this source tree where it is read: the base the
# top-level uses already resolved it against, and one that does not move when
# CMake re-runs itself from the build directory. Left relative, tests/ resolves
# it against tests/ and if(EXISTS) against the working directory.
if(DEFINED JUCE_PATH)
    get_filename_component(DUSKSTUDIO_JUCE_SOURCE_DIR "${JUCE_PATH}" ABSOLUTE)
elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux"
       AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../JUCE-wayland/CMakeLists.txt")
    set(DUSKSTUDIO_JUCE_SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../JUCE-wayland")
elseif(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../JUCE/CMakeLists.txt")
    set(DUSKSTUDIO_JUCE_SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../JUCE")
elseif(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/external/JUCE/CMakeLists.txt")
    set(DUSKSTUDIO_JUCE_SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/external/JUCE")
else()
    message(FATAL_ERROR
        "JUCE not found. Options:\n"
        "  1. Set -DJUCE_PATH=/path/to/JUCE\n"
        "  2. Clone JUCE to ../JUCE (sibling) — or ../JUCE-wayland on Linux\n"
        "  3. Add as submodule: git submodule add https://github.com/juce-framework/JUCE.git external/JUCE")
endif()

message(STATUS "Using JUCE from: ${DUSKSTUDIO_JUCE_SOURCE_DIR}")

# Linux-only: verify our local XEmbed mapping fix is present in the JUCE checkout.
# Stock JUCE 8.0.10 ties the host container's X11 mapping to the embedded
# plugin's _XEMBED_INFO flag, which leaves pure-xcb VST3s (e.g. MininnDrum) as
# blank rectangles. The fix splits WindowMapper by Role; the marker below is in
# our local commit. Detect drift if JUCE is ever updated without re-applying.
#
# Skippable via -DDUSKSTUDIO_SKIP_FORK_CHECK=ON for CI / test builds that use a
# vanilla upstream JUCE clone (no plugin editors involved, so the XEmbed patch
# is irrelevant). Never set this for a distribution build — pure-xcb VST3
# plugins will render blank without the patch.
option(DUSKSTUDIO_SKIP_FORK_CHECK
       "Skip the JUCE-wayland XEmbed patch enforcement (CI / tests only)" OFF)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND NOT DUSKSTUDIO_SKIP_FORK_CHECK)
    set(_duskstudio_xembed_file
        "${DUSKSTUDIO_JUCE_SOURCE_DIR}/modules/juce_gui_extra/native/juce_XEmbedComponent_linux.cpp")
    if(NOT EXISTS "${_duskstudio_xembed_file}")
        message(FATAL_ERROR "Expected JUCE source not found: ${_duskstudio_xembed_file}")
    endif()
    file(READ "${_duskstudio_xembed_file}" _duskstudio_xembed_src)
    if(NOT _duskstudio_xembed_src MATCHES "enum class Role { host, client }")
        message(FATAL_ERROR
            "Dusk Studio requires a patched JUCE: the XEmbed host-mapping fix is missing in\n"
            "  ${_duskstudio_xembed_file}\n"
            "Without it, pure-xcb VST3 plugins (e.g. MininnDrum) render as a blank\n"
            "rectangle. Re-apply the local commit titled\n"
            "  \"XEmbed: stop tying host-window mapping to client _XEMBED_INFO\"\n"
            "in your JUCE checkout, or pull a JUCE branch that contains it.\n"
            "(CI / test builds: pass -DDUSKSTUDIO_SKIP_FORK_CHECK=ON to bypass.)")
    endif()
    unset(_duskstudio_xembed_file)
    unset(_duskstudio_xembed_src)
endif()

# Detect plugdata-team JUCE-wayland's free juce::addDefaultFormatsToManager
# function at configure time. The fork added it + marked the member
# = delete; upstream JUCE only has the member. JuceCompat.h picks the
# right API via the DUSKSTUDIO_JUCE_HAS_FREE_ADD_FORMATS preprocessor define.
# Done at configure time because SFINAE on the free function fails:
# the qualified name lookup happens at template definition, not
# substitution, so calling code wouldn't compile against upstream.
set(DUSKSTUDIO_JUCE_HAS_FREE_ADD_FORMATS OFF)
set(_duskstudio_apf_helpers
    "${DUSKSTUDIO_JUCE_SOURCE_DIR}/modules/juce_audio_processors/format/juce_AudioPluginFormatManagerHelpers.h")
if(EXISTS "${_duskstudio_apf_helpers}")
    file(READ "${_duskstudio_apf_helpers}" _duskstudio_apf_src)
    if(_duskstudio_apf_src MATCHES "addDefaultFormatsToManager")
        set(DUSKSTUDIO_JUCE_HAS_FREE_ADD_FORMATS ON)
        message(STATUS "JUCE has free juce::addDefaultFormatsToManager (wayland fork)")
    endif()
    unset(_duskstudio_apf_src)
endif()
unset(_duskstudio_apf_helpers)

# Detect the wayland fork's WaylandWindowSystem / WaylandSymbols. The
# fork integrates libwayland-client + libdecor directly for top-level
# windowing; upstream JUCE has no such symbols. Dusk Studio's
# PlatformWindowing_Linux.cpp uses them to drive the X11-vs-Wayland
# peer-creation latch + the requestFocusOnMainWaylandSurface roundtrip
# yield. CI builds against upstream JUCE (no Wayland symbols) need
# those code paths stubbed.
set(DUSKSTUDIO_JUCE_HAS_WAYLAND OFF)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    set(_duskstudio_juce_wayland_dir "${DUSKSTUDIO_JUCE_SOURCE_DIR}/modules/juce_gui_basics/native")
    file(GLOB _duskstudio_juce_wayland_files "${_duskstudio_juce_wayland_dir}/*.h")
    foreach(_f ${_duskstudio_juce_wayland_files})
        file(READ "${_f}" _duskstudio_juce_wayland_src)
        if(_duskstudio_juce_wayland_src MATCHES "class +WaylandWindowSystem")
            set(DUSKSTUDIO_JUCE_HAS_WAYLAND ON)
            message(STATUS "JUCE has WaylandWindowSystem (wayland fork): ${_f}")
            break()
        endif()
    endforeach()
    unset(_duskstudio_juce_wayland_files)
    unset(_duskstudio_juce_wayland_src)
    unset(_duskstudio_juce_wayland_dir)
endif()

# EXCLUDE_FROM_ALL keeps JUCE's own install rules out of our install set;
# without it every cpack package carries juceaide, the whole module source
# tree and JUCE's CMake package config. The build is unaffected: the modules
# are INTERFACE libraries and juceaide is an imported executable, so nothing
# in that directory was in the default build to lose.
add_subdirectory(${DUSKSTUDIO_JUCE_SOURCE_DIR} ${CMAKE_CURRENT_BINARY_DIR}/JUCE EXCLUDE_FROM_ALL)
if(DUSKSTUDIO_NATIVE_LV2)
    include(cmake/JuceLv2SystemLibs.cmake)
    duskstudio_link_juce_lv2_to_system_lilv()
else()
    include(cmake/JuceLv2EmptyStateGuard.cmake)
    duskstudio_guard_juce_lv2_empty_state()
endif()

# Dependencies inherit directory options when their subdirectories are added.
# Set these after JUCE builds its configure-time helper, but before compiling
# in-process dependencies so their accesses and synchronization are instrumented.
option(DUSKSTUDIO_ENABLE_ASAN "Enable AddressSanitizer + UBSan" OFF)

option(DUSKSTUDIO_ENABLE_TSAN "Enable ThreadSanitizer (TSan)" OFF)

option(DUSKSTUDIO_ENABLE_RTSAN "Enable RealtimeSanitizer (RTSan, Clang only)" OFF)

if(DUSKSTUDIO_ENABLE_TSAN AND DUSKSTUDIO_ENABLE_ASAN)
    message(FATAL_ERROR
        "DUSKSTUDIO_ENABLE_TSAN and DUSKSTUDIO_ENABLE_ASAN are mutually "
        "exclusive - ThreadSanitizer and AddressSanitizer cannot share "
        "the same binary. Pick one for this configure, and run a "
        "separate build directory for the other.")
endif()

if(DUSKSTUDIO_ENABLE_RTSAN)
    if(DUSKSTUDIO_ENABLE_ASAN OR DUSKSTUDIO_ENABLE_TSAN)
        message(FATAL_ERROR
            "DUSKSTUDIO_ENABLE_RTSAN cannot share a binary with ASan or TSan. "
            "Configure a separate build directory for it.")
    endif()
    if(NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang" OR NOT CMAKE_C_COMPILER_ID MATCHES "Clang"
       OR CMAKE_CXX_SIMULATE_ID STREQUAL "MSVC")
        message(FATAL_ERROR
            "DUSKSTUDIO_ENABLE_RTSAN needs Clang for C and C++ "
            "(CC=clang CXX=clang++); this configure has "
            "${CMAKE_C_COMPILER_ID} and ${CMAKE_CXX_COMPILER_ID}.")
    endif()
    include(CheckCXXSourceCompiles)
    set(CMAKE_REQUIRED_FLAGS "-fsanitize=realtime")
    set(CMAKE_REQUIRED_LINK_OPTIONS "-fsanitize=realtime")
    check_cxx_source_compiles(
        "void f() [[clang::nonblocking]] {} int main() { f(); }"
        DUSKSTUDIO_HAS_RTSAN_RUNTIME)
    unset(CMAKE_REQUIRED_FLAGS)
    unset(CMAKE_REQUIRED_LINK_OPTIONS)
    if(NOT DUSKSTUDIO_HAS_RTSAN_RUNTIME)
        message(FATAL_ERROR
            "${CMAKE_CXX_COMPILER} cannot build and link with "
            "-fsanitize=realtime. RTSan needs Clang 20 or later and its "
            "sanitizer runtime (libclang_rt.rtsan; on Ubuntu the "
            "libclang-rt-dev package).")
    endif()
    # The fast unwinder needs frame pointers for whole report stacks.
    add_compile_options(-fsanitize=realtime -fno-omit-frame-pointer -g)
    add_link_options(-fsanitize=realtime)
endif()

if(DUSKSTUDIO_ENABLE_ASAN AND NOT MSVC)
    add_compile_options(-fsanitize=address,undefined -fno-omit-frame-pointer)
    add_link_options(-fsanitize=address,undefined)
endif()

if(DUSKSTUDIO_ENABLE_TSAN AND NOT MSVC)
    # Keep inlined frames resolvable in optimized sanitizer stack traces.
    add_compile_options(-fsanitize=thread -fno-omit-frame-pointer -g)
    add_link_options(-fsanitize=thread)
endif()

if(WIN32)
    include(cmake/WindowsVBlankGuard.cmake)
    duskstudio_guard_windows_vblank("${DUSKSTUDIO_JUCE_SOURCE_DIR}/modules/juce_gui_basics")
endif()

# App icon. JUCE bakes the PNG into platform-specific resources at
# build time (.ico on Windows, .icns on macOS, embedded data block on
# Linux). Same file is used for both BIG and SMALL - JUCE downscales
# internally as needed. The conditional keeps a fresh checkout
# building when assets/ds-icon.png hasn't been added yet.
set(DUSKSTUDIO_ICON_PATH "${CMAKE_CURRENT_SOURCE_DIR}/assets/ds-icon.png")
if(EXISTS "${DUSKSTUDIO_ICON_PATH}")
    set(DUSKSTUDIO_ICON_ARGS
        ICON_BIG   "${DUSKSTUDIO_ICON_PATH}"
        ICON_SMALL "${DUSKSTUDIO_ICON_PATH}")
    message(STATUS "Dusk Studio app icon: ${DUSKSTUDIO_ICON_PATH}")
else()
    set(DUSKSTUDIO_ICON_ARGS "")
    message(STATUS "Dusk Studio app icon not found at ${DUSKSTUDIO_ICON_PATH} - building without one")
endif()

juce_add_gui_app(DuskStudio
    PRODUCT_NAME       "DuskStudio"
    COMPANY_NAME       "Marc Korte"
    BUNDLE_ID          "audio.dusk.studio"
    VERSION            ${PROJECT_VERSION}
    ${DUSKSTUDIO_ICON_ARGS}
    NEEDS_WAYLAND      TRUE
    HARDENED_RUNTIME_ENABLED TRUE
    HARDENED_RUNTIME_OPTIONS
        com.apple.security.cs.allow-jit
        com.apple.security.cs.allow-unsigned-executable-memory
        com.apple.security.cs.disable-library-validation
        com.apple.security.device.audio-input
    MICROPHONE_PERMISSION_ENABLED TRUE
    MICROPHONE_PERMISSION_TEXT    "Dusk Studio needs microphone access to record audio from your inputs.")

# Runtime app icon. macOS gets it from the .icns in the .app bundle and
# Windows from the .ico baked into the PE resource (both via ICON_BIG above),
# but Linux has no automatic _NET_WM_ICON wiring — JUCE 8 doesn't call
# setIcon on the main peer for you. Embed the PNG and call setIcon
# explicitly in DuskStudioApp::MainWindow so the WM / taskbar / Alt-Tab
# render the brand icon regardless of install layout.
if(EXISTS "${DUSKSTUDIO_ICON_PATH}")
    file(GLOB _dusk_sfz_artwork CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/assets/sfz-instruments/sfz_*.png")
    juce_add_binary_data(DuskStudioBinaryIcon SOURCES "${DUSKSTUDIO_ICON_PATH}" ${_dusk_sfz_artwork})
    target_link_libraries(DuskStudio PRIVATE DuskStudioBinaryIcon)
endif()

# macOS code signing. Ad-hoc by default (works for local dev launch +
# satisfies the runtime-loadable plugin requirement that the host be
# at least ad-hoc signed). Setting
#   -DDUSKSTUDIO_CODESIGN_IDENTITY="Developer ID Application: <name> (TEAMID)"
# at configure time signs the build tree with that identity instead. What a
# DMG ships is the install-stage signature further down, not this one.
if(APPLE)
    set(DUSKSTUDIO_CODESIGN_IDENTITY "-" CACHE STRING "macOS codesign identity. '-' = ad-hoc (default). Override for distribution builds.")
    # Inject LSMinimumSystemVersion into the bundled Info.plist. JUCE 8
    # builds the plist from juce_add_gui_app args but doesn't expose this
    # key directly; without it, Gatekeeper / App Store / older macOS
    # launchers will reject the bundle or run it under broken
    # compatibility shims. plutil -replace -string is idempotent (it
    # overwrites an existing key, or adds it if missing) so reruns
    # don't accumulate. Must run BEFORE codesign so the modified
    # Info.plist hashes are sealed into the signature.
    add_custom_command(TARGET DuskStudio POST_BUILD
        COMMAND plutil -replace LSMinimumSystemVersion -string
                "${CMAKE_OSX_DEPLOYMENT_TARGET}"
                "$<TARGET_BUNDLE_DIR:DuskStudio>/Contents/Info.plist"
        # The file browser lists every mounted volume among its places, and
        # macOS asks before an app may look at a network share or an external
        # disk. Without these the prompt gives no reason.
        COMMAND plutil -replace NSNetworkVolumesUsageDescription -string
                "Dusk Studio lists network volumes in its file browser, so you can open and save sessions and audio on them."
                "$<TARGET_BUNDLE_DIR:DuskStudio>/Contents/Info.plist"
        COMMAND plutil -replace NSRemovableVolumesUsageDescription -string
                "Dusk Studio lists external disks in its file browser, so you can open and save sessions and audio on them."
                "$<TARGET_BUNDLE_DIR:DuskStudio>/Contents/Info.plist"
        # Pass --entitlements pointing at JUCE's generated plist so the
        # allow-jit / allow-unsigned-executable-memory / disable-library-
        # validation flags stay attached. Without this, the resigning
        # below STRIPS the entitlements JUCE already applied; hardened
        # runtime then blocks dlopen / JIT in 3rd-party VSTi plugins
        # and they fail to load with "Plugin was located, but could
        # not be opened". --deep dropped too (deprecated; JUCE has
        # already signed inner Mach-Os).
        COMMAND codesign --force --options runtime
                          --entitlements "${CMAKE_CURRENT_BINARY_DIR}/DuskStudio_artefacts/JuceLibraryCode/DuskStudio.entitlements"
                          --sign "${DUSKSTUDIO_CODESIGN_IDENTITY}"
                          "$<TARGET_BUNDLE_DIR:DuskStudio>"
        COMMENT "patch Info.plist + codesign DuskStudio.app (identity='${DUSKSTUDIO_CODESIGN_IDENTITY}')"
        VERBATIM)
endif()

# Dusk Audio plugins repo — donor for the analog DSP cores (4K EQ filter chain,
# FET/Opto compressor, Pultec EQ, tape saturation, console saturation, plus the
# AnalogEmulation library). Header-only cores are picked up via the include
# paths below; with -DDUSK_PLUGINS_PATH pointing at a plugins checkout, editing
# a header there rebuilds the affected Dusk Studio translation units.
#
# Resolution priority:
#   1. -DDUSK_PLUGINS_PATH (explicit override, e.g. ../plugins to try donor edits)
#   2. the commit named in DONOR_REV, fetched into the build tree. CI and release
#      builds use the same commit, so a default local build matches them.
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/DONOR_REV" DUSKSTUDIO_DONOR_REV)
string(STRIP "${DUSKSTUDIO_DONOR_REV}" DUSKSTUDIO_DONOR_REV)
string(LENGTH "${DUSKSTUDIO_DONOR_REV}" _duskstudio_donor_rev_length)
if(NOT _duskstudio_donor_rev_length EQUAL 40
   OR NOT DUSKSTUDIO_DONOR_REV MATCHES "^[0-9a-f]+$")
    message(FATAL_ERROR "DONOR_REV must hold one full 40-character commit hash")
endif()
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/DONOR_REV")

if(DEFINED DUSK_PLUGINS_PATH)
    get_filename_component(DUSK_PLUGINS_PATH "${DUSK_PLUGINS_PATH}" ABSOLUTE)
    message(STATUS "Using Dusk plugins from: ${DUSK_PLUGINS_PATH}")
else()
    set(_duskstudio_donor_dir "${CMAKE_BINARY_DIR}/_deps/dusk-plugins")
    find_package(Git QUIET)
    set(_duskstudio_donor_head "")
    if(GIT_FOUND AND EXISTS "${_duskstudio_donor_dir}/.git")
        execute_process(
            COMMAND "${GIT_EXECUTABLE}" -C "${_duskstudio_donor_dir}" rev-parse HEAD
            OUTPUT_VARIABLE _duskstudio_donor_head
            OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
    endif()
    if(GIT_FOUND AND NOT _duskstudio_donor_head STREQUAL DUSKSTUDIO_DONOR_REV)
        message(STATUS "Fetching Dusk plugins ${DUSKSTUDIO_DONOR_REV}")
        file(MAKE_DIRECTORY "${_duskstudio_donor_dir}")
        execute_process(
            COMMAND "${GIT_EXECUTABLE}" init -q
            WORKING_DIRECTORY "${_duskstudio_donor_dir}"
            RESULT_VARIABLE _duskstudio_donor_result)
        if(_duskstudio_donor_result EQUAL 0)
            execute_process(
                COMMAND "${GIT_EXECUTABLE}" fetch -q --depth 1
                    https://github.com/dusk-audio/dusk-audio-plugins.git
                    "${DUSKSTUDIO_DONOR_REV}"
                WORKING_DIRECTORY "${_duskstudio_donor_dir}"
                RESULT_VARIABLE _duskstudio_donor_result)
        endif()
        if(_duskstudio_donor_result EQUAL 0)
            execute_process(
                COMMAND "${GIT_EXECUTABLE}" checkout -q --force --detach FETCH_HEAD
                WORKING_DIRECTORY "${_duskstudio_donor_dir}"
                RESULT_VARIABLE _duskstudio_donor_result)
        endif()
        execute_process(
            COMMAND "${GIT_EXECUTABLE}" -C "${_duskstudio_donor_dir}" rev-parse HEAD
            OUTPUT_VARIABLE _duskstudio_donor_head
            OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
    endif()
    if(_duskstudio_donor_head STREQUAL DUSKSTUDIO_DONOR_REV)
        set(DUSK_PLUGINS_PATH "${_duskstudio_donor_dir}")
        message(STATUS "Using Dusk plugins ${DUSKSTUDIO_DONOR_REV} from: ${DUSK_PLUGINS_PATH}")
    else()
        message(FATAL_ERROR
            "Could not fetch Dusk plugins ${DUSKSTUDIO_DONOR_REV} (needs git and "
            "network access to github.com/dusk-audio/dusk-audio-plugins). "
            "Reconfigure with network access, or set "
            "-DDUSK_PLUGINS_PATH=/path/to/plugins.")
    endif()
endif()

if(DEFINED DUSK_PLUGINS_PATH)
    # Locate the donor's framework-free shared DSP surface by its API marker,
    # not by the donor repository's historical directory spelling. This keeps
    # Dusk Studio independent of framework-era naming while the 0.13 branch
    # remains pinned to the audio behavior covered by its A/B tests.
    file(GLOB _duskstudio_donor_dsp_candidates LIST_DIRECTORIES true
        "${DUSK_PLUGINS_PATH}/plugins/shared-*/dsp")
    set(_duskstudio_compatible_donor_dsp_dirs "")
    foreach(_candidate IN LISTS _duskstudio_donor_dsp_candidates)
        if(EXISTS "${_candidate}/FourKEQDSP.hpp"
           AND EXISTS "${_candidate}/DuskOversampler.hpp")
            list(APPEND _duskstudio_compatible_donor_dsp_dirs "${_candidate}")
        endif()
    endforeach()
    list(LENGTH _duskstudio_compatible_donor_dsp_dirs
        _duskstudio_compatible_donor_dsp_dir_count)
    if(_duskstudio_compatible_donor_dsp_dir_count EQUAL 0)
        message(FATAL_ERROR
            "Dusk plugins donor has no compatible framework-free shared DSP directory")
    elseif(_duskstudio_compatible_donor_dsp_dir_count GREATER 1)
        message(FATAL_ERROR
            "Dusk plugins donor has multiple compatible shared DSP directories: "
            "${_duskstudio_compatible_donor_dsp_dirs}")
    endif()
    list(GET _duskstudio_compatible_donor_dsp_dirs 0 DUSKSTUDIO_DONOR_DSP_DIR)
    get_filename_component(DUSKSTUDIO_DONOR_SHARED_DIR
        "${DUSKSTUDIO_DONOR_DSP_DIR}" DIRECTORY)
endif()

# Resolves a framework checkout into <outVar>, or leaves it empty when none is
# present. EXPLICIT names -D variables in preference order; the first one set
# wins, and if what it points at is not a checkout that is a hard error rather
# than a silent fall back to a sibling. SEARCH names directories relative to the
# source tree, tried in order. MARKER is the file that identifies a checkout.
function(duskstudio_resolve_framework_dir outVar)
    cmake_parse_arguments(ARG "" "MARKER;LABEL" "EXPLICIT;SEARCH" ${ARGN})

    foreach(pathVar IN LISTS ARG_EXPLICIT)
        if(DEFINED ${pathVar})
            get_filename_component(explicitDir "${${pathVar}}" ABSOLUTE)
            if(NOT EXISTS "${explicitDir}/${ARG_MARKER}")
                message(FATAL_ERROR
                    "${pathVar}=${${pathVar}} has no ${ARG_MARKER} - it is not a "
                    "${ARG_LABEL} checkout.")
            endif()
            set(${outVar} "${explicitDir}" PARENT_SCOPE)
            return()
        endif()
    endforeach()

    foreach(candidate IN LISTS ARG_SEARCH)
        if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/${candidate}/${ARG_MARKER}")
            set(${outVar} "${CMAKE_CURRENT_SOURCE_DIR}/${candidate}" PARENT_SCOPE)
            return()
        endif()
    endforeach()

    set(${outVar} "" PARENT_SCOPE)
endfunction()

# Native first-party UI surface for the session notepad. The editor is built on
# the same DAF/DGL + Dear ImGui stack selected for the final GUI tower, so the
# feature does not add another JUCE widget that would need to be ported later.
#
# Resolution order per checkout: an explicit path wins, then a sibling clone,
# then the vendored external/ copy. An explicit path that is not a checkout is a hard error
# rather than a silent fall-through to a sibling.
duskstudio_resolve_framework_dir(DUSKSTUDIO_DAF_SOURCE_DIR
    MARKER   CMakeLists.txt
    LABEL    DAF
    EXPLICIT DAF_PATH
    SEARCH   ../DAF external/DAF)
set(DUSKSTUDIO_DAF_WIDGETS_SOURCE_DIR "${DUSKSTUDIO_DAF_SOURCE_DIR}/widgets")

# CI and release builds clone DAF at the commit in DAF_REV. A local checkout
# elsewhere still builds, since moving DAF is normally tried locally first.
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/DAF_REV" DUSKSTUDIO_DAF_REV)
string(STRIP "${DUSKSTUDIO_DAF_REV}" DUSKSTUDIO_DAF_REV)
string(LENGTH "${DUSKSTUDIO_DAF_REV}" _duskstudio_daf_rev_length)
if(NOT _duskstudio_daf_rev_length EQUAL 40
   OR NOT DUSKSTUDIO_DAF_REV MATCHES "^[0-9a-f]+$")
    message(FATAL_ERROR "DAF_REV must hold one full 40-character commit hash")
endif()
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/DAF_REV")
if(DUSKSTUDIO_DAF_SOURCE_DIR AND EXISTS "${DUSKSTUDIO_DAF_SOURCE_DIR}/.git")
    find_package(Git QUIET)
    set(_duskstudio_daf_head "")
    if(GIT_FOUND)
        execute_process(
            COMMAND "${GIT_EXECUTABLE}" -C "${DUSKSTUDIO_DAF_SOURCE_DIR}" rev-parse HEAD
            OUTPUT_VARIABLE _duskstudio_daf_head
            OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
    endif()
    if(_duskstudio_daf_head AND NOT _duskstudio_daf_head STREQUAL DUSKSTUDIO_DAF_REV)
        message(WARNING
            "DAF at ${DUSKSTUDIO_DAF_SOURCE_DIR} is at ${_duskstudio_daf_head}, "
            "but DAF_REV names ${DUSKSTUDIO_DAF_REV}, the commit CI and release "
            "builds use. Check out DAF_REV there to build what they build.")
    endif()
endif()

# A git checkout asks at configure time and on every build whether the two pins
# still hold what has been released. CI does not ask: a pull request must not
# turn red because another repository published, and the release workflow runs
# the same script as a gate of its own. Nor does a Windows host, where the bash
# on PATH is as likely the WSL launcher as a shell that can run the script.
option(DUSKSTUDIO_PIN_CHECK
    "Warn when DONOR_REV or DAF_REV is behind the released plug-ins or DAF main" ON)
find_program(DUSKSTUDIO_PIN_BASH bash)
if(DUSKSTUDIO_PIN_CHECK AND DUSKSTUDIO_PIN_BASH AND NOT CMAKE_HOST_WIN32
   AND NOT DEFINED ENV{CI} AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/.git")
    set(DUSKSTUDIO_PIN_SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}")
    set(DUSKSTUDIO_PIN_CACHE_DIR "${CMAKE_BINARY_DIR}/_deps/pin-check")
    include(cmake/PinCheck.cmake)
    add_custom_target(duskstudio-pin-check ALL
        COMMAND "${CMAKE_COMMAND}"
            "-DDUSKSTUDIO_PIN_BASH=${DUSKSTUDIO_PIN_BASH}"
            "-DDUSKSTUDIO_PIN_SOURCE_DIR=${DUSKSTUDIO_PIN_SOURCE_DIR}"
            "-DDUSKSTUDIO_PIN_CACHE_DIR=${DUSKSTUDIO_PIN_CACHE_DIR}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/PinCheck.cmake"
        VERBATIM)
    add_dependencies(DuskStudio duskstudio-pin-check)
endif()

# The console and the GUI tower's ported dialogs and panels are native DAF views, so
# the app needs the native UI. OFF is for a tree that builds only the tests: it may
# lack the DAF checkout, and its DuskStudio target leaves the default build. Only
# such a tree defaults to whether DAF is there; an app tree without DAF fails below,
# naming what is missing.
set(DUSKSTUDIO_NATIVE_UI_DEPS_FOUND OFF)
if(DUSKSTUDIO_DAF_SOURCE_DIR AND EXISTS "${DUSKSTUDIO_DAF_WIDGETS_SOURCE_DIR}/imgui/DearImGui.hpp")
    set(DUSKSTUDIO_NATIVE_UI_DEPS_FOUND ON)
endif()
set(_duskstudio_native_ui_default ON)
if(DUSKSTUDIO_BUILD_TESTS)
    set(_duskstudio_native_ui_default ${DUSKSTUDIO_NATIVE_UI_DEPS_FOUND})
endif()
option(DUSKSTUDIO_ENABLE_NATIVE_UI
       "Build the native DAF/DGL + Dear ImGui views (console, notepad, dialogs and panels)"
       ${_duskstudio_native_ui_default})
if(NOT DUSKSTUDIO_ENABLE_NATIVE_UI)
    if(NOT DUSKSTUDIO_BUILD_TESTS)
        message(FATAL_ERROR
            "Dusk Studio's console is a native DAF view, so the app cannot build with "
            "-DDUSKSTUDIO_ENABLE_NATIVE_UI=OFF. Configure with it ON and DAF from "
            "-DDAF_PATH=/path/to/DAF or a clone at ../DAF, or add "
            "-DDUSKSTUDIO_BUILD_TESTS=ON for a tree that builds only the tests.")
    endif()
    set_target_properties(DuskStudio PROPERTIES EXCLUDE_FROM_ALL TRUE)
    message(STATUS "Native UI: off - this tree builds the tests; the DuskStudio target is left out of the default build")
endif()

if(DUSKSTUDIO_ENABLE_NATIVE_UI OR DUSKSTUDIO_BUILD_TESTS)
    include(cmake/BidiText.cmake)
endif()

if(DUSKSTUDIO_NATIVE_UI_DEPS_FOUND)
    add_library(dusk_cjk_font STATIC src/ui/imgui/CjkFont.cpp)
    target_compile_features(dusk_cjk_font PUBLIC cxx_std_17)
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        find_package(Freetype REQUIRED)
        find_package(PkgConfig REQUIRED)
        pkg_check_modules(DUSK_FONTCONFIG REQUIRED IMPORTED_TARGET fontconfig)
        target_link_libraries(dusk_cjk_font PRIVATE Freetype::Freetype PkgConfig::DUSK_FONTCONFIG)
    elseif(APPLE)
        target_link_libraries(dusk_cjk_font PRIVATE "-framework CoreText" "-framework CoreGraphics" "-framework CoreFoundation")
    elseif(WIN32)
        target_link_libraries(dusk_cjk_font PRIVATE dwrite)
    endif()
endif()

if(WIN32)
    set(DUSKSTUDIO_WINDOWS_SOFTWARE_OPENGL_DIR "" CACHE PATH
        "Directory containing the pinned x64 Mesa opengl32.dll and libgallium_wgl.dll")
    if(DUSKSTUDIO_WINDOWS_SOFTWARE_OPENGL_DIR)
        foreach(_duskstudio_mesa_file opengl32.dll libgallium_wgl.dll)
            if(NOT EXISTS "${DUSKSTUDIO_WINDOWS_SOFTWARE_OPENGL_DIR}/${_duskstudio_mesa_file}")
                message(FATAL_ERROR
                    "DUSKSTUDIO_WINDOWS_SOFTWARE_OPENGL_DIR is missing ${_duskstudio_mesa_file}: "
                    "${DUSKSTUDIO_WINDOWS_SOFTWARE_OPENGL_DIR}")
            endif()
        endforeach()
        message(STATUS
            "Windows notepad software renderer: ${DUSKSTUDIO_WINDOWS_SOFTWARE_OPENGL_DIR}")
    endif()
endif()

if(DUSKSTUDIO_ENABLE_NATIVE_UI)
    if(NOT DUSKSTUDIO_DAF_SOURCE_DIR)
        message(FATAL_ERROR
            "Dusk Studio's console needs DAF, and no DAF checkout was found: "
            "-DDAF_PATH is not set and neither ../DAF nor external/DAF holds one. "
            "Set -DDAF_PATH=/path/to/DAF, clone DAF to ../DAF, or initialise "
            "external/DAF. A tree that builds only the tests can instead configure "
            "with -DDUSKSTUDIO_BUILD_TESTS=ON -DDUSKSTUDIO_ENABLE_NATIVE_UI=OFF.")
    endif()
    if(NOT EXISTS "${DUSKSTUDIO_DAF_WIDGETS_SOURCE_DIR}/imgui/DearImGui.hpp")
        message(FATAL_ERROR
            "Dusk Studio's console needs DAF's widgets/ tree, and the DAF at "
            "${DUSKSTUDIO_DAF_SOURCE_DIR} has no widgets/imgui/DearImGui.hpp. "
            "Set -DDAF_PATH to a full DAF checkout or update ../DAF. A tree that "
            "builds only the tests can instead configure with "
            "-DDUSKSTUDIO_BUILD_TESTS=ON -DDUSKSTUDIO_ENABLE_NATIVE_UI=OFF.")
    endif()

    message(STATUS "Using DAF from: ${DUSKSTUDIO_DAF_SOURCE_DIR}")
    message(STATUS "Using DAF widgets from: ${DUSKSTUDIO_DAF_WIDGETS_SOURCE_DIR}")

    include(cmake/NativeWaylandCapabilities.cmake)
    duskstudio_check_shared_wayland(DUSKSTUDIO_HAS_SHARED_WAYLAND)
    if(DUSKSTUDIO_HAS_SHARED_WAYLAND)
        # A normal variable rather than the cache, so a tree reconfigured
        # against frameworks without the shared APIs is back on DAF's default.
        if(NOT DGL_BACKEND OR DGL_BACKEND STREQUAL "auto")
            set(DGL_BACKEND both)
        endif()
        message(STATUS "Native Wayland embedding: shared host connection supported")
    endif()

    set(DAF_LIBRARIES OFF CACHE BOOL "Build DAF's complete library set" FORCE)
    set(DAF_EXAMPLES OFF CACHE BOOL "Build DAF examples" FORCE)
    add_subdirectory("${DUSKSTUDIO_DAF_SOURCE_DIR}"
                     "${CMAKE_CURRENT_BINARY_DIR}/DAF" EXCLUDE_FROM_ALL)
    daf__add_dgl_opengl3(TRUE TRUE FALSE)
    daf__add_widgets_dusk()
    daf__add_widgets_imgui(dgl-opengl3)
    target_compile_options(dgl-opengl3 PRIVATE
        $<$<COMPILE_LANG_AND_ID:CXX,GNU>:-Wno-cpp;-Wno-stringop-overflow>
        $<$<COMPILE_LANG_AND_ID:CXX,Clang,AppleClang>:-Wno-cpp>)

    add_library(dusk_native_ui STATIC
        src/ui/imgui/AtlasImage.cpp
        src/ui/imgui/DuskImGuiHost.cpp
        src/ui/imgui/SharedWaylandApplication.cpp
        src/ui/imgui/DuskTheme.cpp
        src/ui/imgui/DuskPanelWindow.cpp
        src/ui/imgui/PanelCover.cpp
        src/ui/a11y/AccessibilityFixture.cpp
        src/ui/imgui/PanelText.cpp
        src/ui/imgui/PanelFontFallback.cpp
        src/ui/NotepadDocument.cpp
        src/ui/NotepadChords.cpp
        src/ui/NotepadEditorCore.cpp
        src/ui/NotepadEditor.cpp
        src/ui/NativeNotepadWindow.cpp)
    target_include_directories(dusk_native_ui PRIVATE
        "${DUSKSTUDIO_DAF_WIDGETS_SOURCE_DIR}/imgui"
        "${DUSKSTUDIO_DAF_WIDGETS_SOURCE_DIR}/dusk"
        # SharedWaylandApplication.cpp's protocol types; found by the check above.
        $<$<BOOL:${DUSKSTUDIO_HAS_SHARED_WAYLAND}>:${DUSK_NATIVE_WAYLAND_INCLUDE_DIRS}>)

    target_link_libraries(dusk_native_ui PRIVATE
        dusk_bidi_text
        dusk_cjk_font
        dgl-opengl3
        dgl-opengl3-definitions
        dgl-system-libs-definitions
        daf-widgets-imgui
        daf-widgets-dusk
        dusk_a11y)
    target_compile_features(dusk_native_ui PUBLIC cxx_std_17)
    target_compile_definitions(dusk_native_ui PUBLIC
        $<$<BOOL:${DUSKSTUDIO_HAS_SHARED_WAYLAND}>:DUSKSTUDIO_HAS_SHARED_WAYLAND=1>)

    target_link_libraries(DuskStudio PRIVATE dusk_native_ui)
    target_compile_definitions(DuskStudio PRIVATE DUSKSTUDIO_HAS_NATIVE_UI=1)

    if(DUSKSTUDIO_HAS_SHARED_WAYLAND)
        add_executable(dusk-native-wayland-probe EXCLUDE_FROM_ALL
            tests/native_wayland_embed.cpp
            src/foundation/MessageThread.cpp
            src/ui/DimOverlay.cpp
            src/ui/imgui/DafEditorHost.cpp
            src/ui/imgui/PanelCover.cpp
            src/ui/PlatformWindowing_Linux.cpp)
        target_compile_definitions(dusk-native-wayland-probe PRIVATE
            DUSKSTUDIO_JUCE_HAS_WAYLAND=1
            JUCE_GLOBAL_MODULE_SETTINGS_INCLUDED=1
            JUCE_STANDALONE_APPLICATION=1
            JUCE_WAYLAND=1
            JUCE_USE_CURL=0
            JUCE_WEB_BROWSER=0)
        target_compile_features(dusk-native-wayland-probe PRIVATE cxx_std_17)
        target_include_directories(dusk-native-wayland-probe PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
        target_link_libraries(dusk-native-wayland-probe PRIVATE
            dusk_native_ui
            daf-widgets-dusk
            dgl-opengl3
            dgl-opengl3-definitions
            dgl-system-libs-definitions
            juce::juce_gui_extra
            juce::pkgconfig_JUCE_WAYLAND_LINUX_DEPS)
        set_target_properties(dusk-native-wayland-probe PROPERTIES
            RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/native-tests")
    endif()

    # The panel views read the session's atomics directly, so they compile in the
    # app target where those headers already resolve rather than in the framework
    # library. They need Dear ImGui and the widget kit's headers only; the DGL half
    # of the stack stays behind DuskPanelWindow.
    target_sources(DuskStudio PRIVATE
        src/ui/imgui/AudioEditorView.cpp
        src/ui/imgui/PianoRollView.cpp
        src/ui/imgui/AudioDeviceSelector.cpp
        src/ui/imgui/AudioSettingsView.cpp
        src/ui/imgui/CompEditorHost.cpp
        src/ui/imgui/AlertView.cpp
        src/ui/imgui/AuxSendsView.cpp
        src/ui/imgui/BusEqView.cpp
        src/ui/imgui/ContextMenuView.cpp
        src/ui/imgui/FreezeView.cpp
        src/ui/imgui/HardwareInsertView.cpp
        src/ui/imgui/IoConfigView.cpp
        src/ui/imgui/PluginPickerView.cpp
        src/ui/imgui/PanelMeasure.cpp
        src/ui/imgui/MasteringCompView.cpp
        src/ui/imgui/MasteringEqView.cpp
        src/ui/imgui/BuiltinLaneView.cpp
        src/ui/imgui/BuiltinUnitView.cpp
        src/ui/imgui/DafEditorHost.cpp
        src/ui/imgui/MasteringLimiterView.cpp
        src/ui/imgui/MasteringPageView.cpp
        src/ui/imgui/MasteringPhaseView.cpp
        src/ui/imgui/PanelControls.cpp
        src/ui/imgui/PanelTextItems.cpp
        src/ui/imgui/RenderProgressView.cpp
        src/ui/mastering/MasterExport.cpp
        src/ui/imgui/SfzRepositoryView.cpp
        src/ui/imgui/SfzArtwork.cpp
        src/ui/imgui/StartupView.cpp
        src/ui/imgui/VirtualKeyboardView.cpp)
    target_include_directories(DuskStudio PRIVATE
        "${DUSKSTUDIO_DAF_WIDGETS_SOURCE_DIR}/imgui"
        "${DUSKSTUDIO_DAF_WIDGETS_SOURCE_DIR}/dusk")
    target_include_directories(DuskStudio SYSTEM PRIVATE "${DUSKSTUDIO_DAF_SOURCE_DIR}/dgl")

    # Gate spike for the GUI tower: a standalone framework application window rendering one
    # channel strip, used to measure frame cost and prove the shell. It ships with nothing,
    # links no part of the app, and stays off unless asked for. Configure a separate build
    # directory for it, since the windowing backend is a per-configure choice: use
    # -DDGL_BACKEND=wayland there to keep a dual-stack box off XWayland.
    option(DUSKSTUDIO_BUILD_GUI_SPIKE "Build the non-shipping GUI tower gate spike" OFF)
    if(DUSKSTUDIO_BUILD_GUI_SPIKE)
        add_executable(dusk-gui-spike
            tools/gui-spike/GuiSpikeMain.cpp
            tools/gui-spike/ChannelStripView.cpp
            src/ui/imgui/DuskTheme.cpp)
        target_include_directories(dusk-gui-spike PRIVATE
            "${DUSKSTUDIO_DAF_WIDGETS_SOURCE_DIR}/imgui"
            "${DUSKSTUDIO_DAF_WIDGETS_SOURCE_DIR}/dusk")
        target_link_libraries(dusk-gui-spike PRIVATE
            dgl-opengl3
            dgl-opengl3-definitions
            dgl-system-libs-definitions
            daf-widgets-imgui
            daf-widgets-dusk)
        target_compile_features(dusk-gui-spike PRIVATE cxx_std_17)
        set_target_properties(dusk-gui-spike PROPERTIES
            RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/gui-spike")
    endif()

    if(WIN32)
        # The system OpenGL path can be GDI Generic 1.1 on VMs and over Remote
        # Desktop. The MSI puts Mesa beside DuskStudio.exe, and Main.cpp selects
        # llvmpipe during static initialisation, before the first GL context is
        # created. Doing this in the real process also covers taskbar pins,
        # command-line launches and file associations, not just MSI shortcuts.
        if(DUSKSTUDIO_WINDOWS_SOFTWARE_OPENGL_DIR)
            target_compile_definitions(DuskStudio PRIVATE
                DUSKSTUDIO_USE_WINDOWS_SOFTWARE_OPENGL=1)
            target_compile_definitions(dusk_native_ui PRIVATE
                DUSKSTUDIO_USE_WINDOWS_SOFTWARE_OPENGL=1)

            # This imports opengl32.dll before C++ initialisers run, uses the
            # exact startup selector compiled into the app, creates a real WGL
            # context, and fails unless Mesa reports llvmpipe. The Windows CI
            # executes it after the normal Release build.
            add_executable(dusk-windows-software-opengl-probe
                tools/windows-software-opengl-probe.cpp)
            target_include_directories(dusk-windows-software-opengl-probe PRIVATE src)
            target_compile_features(dusk-windows-software-opengl-probe PRIVATE cxx_std_17)
            target_compile_definitions(dusk-windows-software-opengl-probe PRIVATE
                DUSKSTUDIO_USE_WINDOWS_SOFTWARE_OPENGL=1)
            target_link_libraries(dusk-windows-software-opengl-probe PRIVATE
                opengl32 gdi32 user32)
            add_custom_command(TARGET dusk-windows-software-opengl-probe POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "${DUSKSTUDIO_WINDOWS_SOFTWARE_OPENGL_DIR}/opengl32.dll"
                    "${DUSKSTUDIO_WINDOWS_SOFTWARE_OPENGL_DIR}/libgallium_wgl.dll"
                    "$<TARGET_FILE_DIR:dusk-windows-software-opengl-probe>"
                VERBATIM)
            add_custom_command(TARGET DuskStudio POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "${DUSKSTUDIO_WINDOWS_SOFTWARE_OPENGL_DIR}/opengl32.dll"
                    "${DUSKSTUDIO_WINDOWS_SOFTWARE_OPENGL_DIR}/libgallium_wgl.dll"
                    "$<TARGET_FILE_DIR:DuskStudio>"
                VERBATIM)
        endif()
    endif()
endif()

target_sources(DuskStudio PRIVATE
    src/Main.cpp
    src/DuskStudioApp.cpp
    src/foundation/Fft.cpp
    src/foundation/MessageThread.cpp
    src/foundation/RtWakeEvent.cpp
    src/foundation/ThreadName.cpp
    src/foundation/UndoManager.cpp
    # Native CLAP sources are added below, gated by DUSKSTUDIO_HAS_NATIVE_CLAP.
    src/engine/AudioEngine.cpp
    src/engine/AudioWorkerPool.cpp
    src/engine/KeyRouting.cpp
    src/engine/RealtimeScheduling.cpp
    src/engine/BounceEngine.cpp
    src/engine/DpAligner.cpp
    src/engine/DpImporter.cpp
    src/engine/LameMp3Writer.cpp
    src/engine/FileImporter.cpp
    src/engine/MasteringPlayer.cpp
    src/engine/MidiClockEmitter.cpp
    src/engine/MidiSyncReceiver.cpp
    src/engine/MidiTimeCodeReceiver.cpp
    src/engine/McuReceiver.cpp
    src/engine/McuController.cpp
    src/engine/MidiTimeCodeEmitter.cpp
    src/engine/builtin/BuiltinInstance.cpp
    src/engine/builtin/BuiltinRegistry.cpp
    src/engine/builtin/DafUnitInstance.cpp
    src/engine/builtin/UtilityUnit.cpp
    # DeviceManager: native orchestrator on Linux (DeviceManager.cpp), JUCE-wrapped
    # fallback off Linux (DeviceManagerJuce.cpp). Gated below the target_sources().
    src/engine/midi/MidiDevices.cpp
    src/engine/midi/MidiFileReader.cpp
    src/engine/midi/MidiFileWriter.cpp
    src/session/MidiRecovery.cpp
    src/session/MidiRecoveryWriter.cpp
    src/session/SavedLv2States.cpp
    src/session/SessionBackups.cpp
    src/engine/NativePluginCache.cpp
    src/engine/PlaybackEngine.cpp
    src/engine/PluginDescriptor.cpp
    src/engine/JuceLv2TempFolders.cpp
    src/engine/PluginManager.cpp
    src/engine/ScanProcess.cpp
    src/engine/PluginSlot.cpp
    src/engine/sfz/SfzLibrary.cpp
    src/ui/multisample/SfzLibraryPanel.cpp
    src/engine/MidiCaptureStream.cpp
    src/engine/MidiReplace.cpp
    src/engine/RecordManager.cpp
    src/engine/ShutdownPhases.cpp
    src/engine/scenario/ScenarioContext.cpp
    src/engine/scenario/ScenarioFixtures.cpp
    src/engine/scenario/ScenarioWorld.cpp
    src/engine/scenario/SuiteRunner.cpp
    src/engine/scenario/cases/automation.cpp
    src/engine/scenario/cases/bounce.cpp
    src/engine/scenario/cases/clap_choke_on_stop_only.cpp
    src/engine/scenario/cases/clap_latency_restart.cpp
    src/engine/scenario/cases/clap_queued_param_capture.cpp
    src/engine/scenario/cases/clap_state_roundtrip.cpp
    src/engine/scenario/cases/clone_track_keeps_native_state.cpp
    src/engine/scenario/cases/comp_stage_latency.cpp
    src/engine/scenario/cases/comp_stage_suspension.cpp
    src/engine/scenario/cases/comp_strip_unmute.cpp
    src/engine/scenario/cases/sidechain_key.cpp
    src/engine/scenario/cases/device_clock_follow.cpp
    src/engine/scenario/cases/device_loss.cpp
    src/engine/scenario/cases/engine_muted_midi_track_skips_chain.cpp
    src/engine/scenario/cases/engine_rt_callback_full_load.cpp
    src/engine/scenario/cases/import_smf_irregular.cpp
    src/engine/scenario/cases/lv2_earlier_saves.cpp
    src/engine/scenario/cases/lv2_file_state_inside_session.cpp
    src/engine/scenario/cases/lv2_large_store_timing_bound.cpp
    src/engine/scenario/cases/lv2_params_numbering_stable.cpp
    src/engine/scenario/cases/lv2_worker_bounce.cpp
    src/engine/scenario/cases/managed_sfz_relink.cpp
    src/engine/scenario/cases/markers.cpp
    src/engine/scenario/cases/metronome_click.cpp
    src/engine/scenario/cases/midi_bindings.cpp
    src/engine/scenario/cases/midi_target_matrix.cpp
    src/engine/scenario/cases/midi_dropped_block_releases.cpp
    src/engine/scenario/cases/midi_insert_unfed_releases.cpp
    src/engine/scenario/cases/midi_merge_pending.cpp
    src/engine/scenario/cases/midi_out_dense_block.cpp
    src/engine/scenario/cases/midi_panic_all_paths.cpp
    src/engine/scenario/cases/midi_release_lifts_timeline_pedal.cpp
    src/engine/scenario/cases/midi_route_change_releases.cpp
    src/engine/scenario/cases/midi_seam_keeps_live_keys.cpp
    src/engine/scenario/cases/midi_other_hosts_seams.cpp
    src/engine/scenario/cases/midi_audition.cpp
    src/engine/scenario/cases/midi_audition_output.cpp
    src/engine/scenario/cases/midi_timeline_edit_releases.cpp
    src/engine/scenario/cases/mint_oop_fixture.cpp
    src/engine/scenario/cases/move_tracks.cpp
    src/engine/scenario/cases/offline_insert_no_pdc.cpp
    src/engine/scenario/cases/oop_killed_child_bypasses.cpp
    src/engine/scenario/cases/oop_load_does_not_block_message_thread.cpp
    src/engine/scenario/cases/oop_quit_during_load_bounded.cpp
    src/engine/scenario/cases/oop_rapid_switching_safe.cpp
    src/engine/scenario/cases/oop_unload_reaps_child.cpp
    src/engine/scenario/cases/pipeline_selftest.cpp
    src/engine/scenario/cases/print_alignment.cpp
    src/engine/scenario/cases/print_freeze.cpp
    src/engine/scenario/cases/print_playback.cpp
    src/engine/scenario/cases/punch_playback.cpp
    src/engine/scenario/cases/realtime_restore.cpp
    src/engine/scenario/cases/region_editing.cpp
    src/engine/scenario/cases/scan_cancel_au.cpp
    src/engine/scenario/cases/scan_cancel_lv2.cpp
    src/engine/scenario/cases/sfz_bounce_tails.cpp
    src/engine/scenario/cases/sfz_loaded_instrument_sounds.cpp
    src/engine/scenario/cases/strip_dsp.cpp
    src/engine/scenario/cases/takes.cpp
    src/engine/scenario/cases/transport.cpp
    src/engine/scenario/cases/vst3_io_restart.cpp
    src/engine/scenario/cases/vst3_noteoff_fallback.cpp
    src/engine/scenario/cases/vst3_standard_session_migration.cpp
    src/engine/scenario/cases/vst3_stop_ends_mapped_synth_notes.cpp
    src/dsp/AuxLaneStrip.cpp
    src/dsp/BusStrip.cpp
    src/dsp/BusToneEq.cpp
    src/dsp/StripGate.cpp
    src/dsp/TapeReturn.cpp
    src/dsp/BrickwallLimiter.cpp
    src/dsp/ChannelStrip.cpp
    src/dsp/CompStageAlign.cpp
    src/dsp/HardwareInsertSlot.cpp
    src/dsp/LoudnessMeter.cpp
    src/dsp/MasterBus.cpp
    src/dsp/MasteringChain.cpp
    src/dsp/MasteringDigitalEq.cpp
    src/dsp/PhaseAnalyzer.cpp
    src/dsp/Metronome.cpp
    src/session/MarkerEditActions.cpp
    src/session/RecentSessions.cpp
    src/session/AutomationLaneEdit.cpp
    src/session/AutomationRecorder.cpp
    src/session/RegionEditActions.cpp
    src/session/RegionJoin.cpp
    src/session/TakeComp.cpp
    src/dsp/ChordAnalyzer.cpp
    src/session/MidiBindings.cpp
    src/session/MidiLearnMenu.cpp
    src/session/MidiBindingsPreset.cpp
    src/session/CompMigration.cpp
    src/session/CompParams.cpp
    src/session/Session.cpp
    src/session/StripSettings.cpp
    src/session/SessionSerializer.cpp
    src/session/UnreferencedAudio.cpp
    src/session/SessionTemplates.cpp
    src/util/CrashHandler.cpp
    src/util/HostInfo.cpp
    src/util/LogFile.cpp
    src/util/SingleInstance.cpp
    src/ui/AppConfig.cpp
    src/ui/AuxLaneComponent.cpp
    src/ui/AlertLayout.cpp
    src/ui/DuskAlerts.cpp
    src/ui/DuskComboBox.cpp
    src/ui/DuskContextMenu.cpp
    src/ui/CursorOverlay.cpp
    src/ui/DuskFileBrowser.cpp
    src/ui/FileBrowserChoice.cpp
    src/ui/EditCursors.cpp
    src/ui/AuxView.cpp
    src/ui/BounceDialog.cpp
    src/ui/ChannelStripComponent.cpp
    src/ui/SelfTestPanel.cpp
    src/engine/AudioPipelineSelfTest.cpp
    src/ui/ConsoleView.cpp
    src/ui/DimOverlay.cpp
    src/ui/FreezeModel.cpp
    src/ui/HardwareInsertModel.cpp
    src/ui/ImportTargetPicker.cpp
    src/ui/IoConfigModel.cpp
    src/ui/GuiScenarios.cpp
    src/ui/scenario/GuiScenarioSupport.cpp
    src/ui/scenario/ModalAppearanceChecks.cpp
    src/ui/scenario/cases/gui_alerts.cpp
    src/ui/scenario/cases/gui_accessibility.cpp
    src/ui/scenario/cases/gui_audio_editor.cpp
    src/ui/scenario/cases/gui_audio_editor_keys.cpp
    src/ui/scenario/cases/gui_audio_takes.cpp
    src/ui/scenario/cases/gui_comp_editors.cpp
    src/ui/scenario/cases/gui_comp_faces.cpp
    src/ui/scenario/cases/gui_console_bench.cpp
    src/ui/scenario/cases/gui_console_bus.cpp
    src/ui/scenario/cases/gui_console_editors.cpp
    src/ui/scenario/cases/gui_console_master.cpp
    src/ui/scenario/cases/gui_console_comp.cpp
    src/ui/scenario/cases/gui_console_native.cpp
    src/ui/scenario/cases/gui_console_real_input.cpp
    src/ui/scenario/cases/gui_console_sends.cpp
    src/ui/scenario/cases/gui_console_tooltips.cpp
    src/ui/scenario/cases/gui_dialogs.cpp
    src/ui/scenario/cases/gui_editor_frames.cpp
    src/ui/scenario/cases/gui_idle_window.cpp
    src/ui/scenario/cases/gui_import_browser.cpp
    src/ui/scenario/cases/gui_keyboard_transport.cpp
    src/ui/scenario/cases/gui_mastering_bounce.cpp
    src/ui/scenario/cases/gui_mastering_comp.cpp
    src/ui/scenario/cases/gui_mastering_export.cpp
    src/ui/scenario/cases/gui_mastering_guards.cpp
    src/ui/scenario/cases/gui_meters.cpp
    src/ui/scenario/cases/gui_midi_learn_plugins.cpp
    src/ui/scenario/cases/gui_midi_recovery.cpp
    src/ui/scenario/cases/gui_mixer.cpp
    src/ui/scenario/cases/gui_panel_frames.cpp
    src/ui/scenario/cases/gui_piano_roll.cpp
    src/ui/scenario/cases/gui_piano_roll_audition.cpp
    src/ui/scenario/cases/gui_plugin_editors.cpp
    src/ui/scenario/cases/gui_plugin_folders.cpp
    src/ui/scenario/cases/gui_regions_markers.cpp
    src/ui/scenario/cases/gui_session_backups.cpp
    src/ui/scenario/cases/gui_session_dirty.cpp
    src/ui/scenario/cases/gui_session_file.cpp
    src/ui/scenario/cases/gui_sfz_live.cpp
    src/ui/scenario/cases/gui_sfz_repository.cpp
    src/ui/scenario/cases/gui_startup_quit.cpp
    src/ui/scenario/cases/gui_status_bar.cpp
    src/ui/scenario/cases/gui_timeline_drawing.cpp
    src/ui/scenario/cases/gui_tracks.cpp
    src/ui/MainComponent.cpp
    src/ui/ScreenshotCapture.cpp
    src/ui/MultiImportTargetPicker.cpp
    src/ui/MasteringView.cpp
    src/ui/mastering/MasteringPageModel.cpp
    src/ui/MidiBindingsPanel.cpp
    src/ui/PianoRollEdit.cpp
    src/ui/PluginPickerHelpers.cpp
    src/ui/PluginPickerModel.cpp
    src/ui/PluginScanModal.cpp
    src/ui/SystemStatusBar.cpp
    src/ui/EditModeToolbar.cpp
    src/ui/TapeStrip.cpp
    src/ui/MiniTimelineStrip.cpp
    src/ui/TransportBar.cpp
    src/ui/WindowState.cpp)

# The console. Its model, controller and layout build in every configuration;
# its views draw through the native UI. Console chunks add their sources here.
set(DUSK_CONSOLE_SOURCES
    src/ui/console/ConsoleController.cpp
    src/ui/console/ConsoleModel.cpp
    src/ui/console/StripLayout.cpp
    src/ui/console/ConsoleParameters.cpp
    src/ui/console/ConsoleSemantics.cpp
    src/ui/console/ValueText.cpp
    src/ui/console/ConsoleMenus.cpp
    src/ui/console/ConsoleEditors.cpp
    src/ui/console/AuxLaneModel.cpp
    src/ui/console/StripActions.cpp
    src/ui/console/ConsoleTooltips.cpp)
if(DUSKSTUDIO_ENABLE_NATIVE_UI)
    list(APPEND DUSK_CONSOLE_SOURCES
        src/ui/console/ConsoleSurface.cpp
        src/ui/console/MasterStripView.cpp
        src/ui/console/TapeModule.cpp
        src/ui/console/ConsoleAccessibility.cpp
        src/ui/console/ChannelStripView.cpp
        src/ui/console/SendsSection.cpp
        src/ui/console/CompSection.cpp
        src/ui/console/EqSection.cpp
        src/ui/console/BusStripView.cpp
        src/ui/console/AuxReturnView.cpp
        src/ui/console/AuxSourcesView.cpp
        src/ui/console/ModuleEditors.cpp
        src/ui/console/PanelDialog.cpp
        src/ui/console/IoPanel.cpp
        src/ui/console/HardwareInsertDialog.cpp
        src/ui/console/FreezePanel.cpp)
endif()
target_sources(DuskStudio PRIVATE ${DUSK_CONSOLE_SOURCES})

# libsndfile backs all audio file I/O and is required on every platform. The
# exported config package is preferred because a static libsndfile (the vcpkg
# x64-windows-static build) only links once its codec dependencies - FLAC, Ogg,
# Opus, mpg123 - are on the link line, and just the config target carries them.
# Installs that ship no config (autotools-era distro packages) fall back to a
# plain library search, where the shared object resolves its own dependencies.
# Both app and test targets link the resulting dusk_sndfile interface.
add_library(dusk_sndfile INTERFACE)
find_package(SndFile CONFIG QUIET)
if(SndFile_FOUND)
    target_link_libraries(dusk_sndfile INTERFACE SndFile::sndfile)
    message(STATUS "libsndfile: config package (${SndFile_DIR})")
else()
    find_library(SNDFILE_LIBRARY NAMES sndfile)
    find_path(SNDFILE_INCLUDE_DIR sndfile.h)
    if(NOT (SNDFILE_LIBRARY AND SNDFILE_INCLUDE_DIR))
        message(FATAL_ERROR
            "libsndfile development files are required (all audio file I/O goes "
            "through it). Linux: libsndfile1-dev. macOS: run "
            "scripts/build-macos-runtime-deps.sh <prefix> and configure with "
            "-DCMAKE_PREFIX_PATH=<prefix> and "
            "PKG_CONFIG_LIBDIR=<prefix>/lib/pkgconfig:<prefix>/share/pkgconfig "
            "(Homebrew builds target a newer macOS and fail packaging). "
            "Windows: vcpkg install --triplet x64-windows-static from the repo "
            "root (vcpkg.json declares it).")
    endif()
    target_include_directories(dusk_sndfile SYSTEM INTERFACE "${SNDFILE_INCLUDE_DIR}")
    target_link_libraries(dusk_sndfile INTERFACE "${SNDFILE_LIBRARY}")
    message(STATUS "libsndfile: ${SNDFILE_LIBRARY}")
endif()

target_sources(DuskStudio PRIVATE
    src/engine/audiofile/BufferedFileReader.cpp
    src/engine/audiofile/ReaderFillPool.cpp
    src/engine/audiofile/FileReader.cpp
    src/engine/audiofile/WaveformPeaks.cpp
    src/engine/audiofile/FileWriter.cpp
    src/engine/audiofile/ThreadedFileWriter.cpp
    src/engine/audiofile/WriterDrainPool.cpp)
target_link_libraries(DuskStudio PRIVATE dusk_sndfile)

# Signed SFZ catalogs use detached Ed25519 signatures. Windows consumes the
# static vcpkg manifest prefix and macOS links a deployment-target-matched
# static archive, so neither ships an extra library. A Linux build resolves the
# distro library by default, which is what a distro package wants; the portable
# tarball cannot, because a binary linked against one distro's soname does not
# start on any other. The release workflow supplies DUSKSTUDIO_SODIUM_ROOT to
# get the same static archive the other two platforms already use.
add_library(dusk_sodium INTERFACE)
set(DUSKSTUDIO_SODIUM_ROOT "" CACHE PATH
    "Optional libsodium installation prefix for Dusk Studio")
if(APPLE OR (UNIX AND DUSKSTUDIO_SODIUM_ROOT))
    find_path(DUSKSTUDIO_SODIUM_INCLUDE_DIR sodium.h
        HINTS "${DUSKSTUDIO_SODIUM_ROOT}"
        PATH_SUFFIXES include)
    find_file(DUSKSTUDIO_SODIUM_STATIC_LIBRARY NAMES libsodium.a
        HINTS "${DUSKSTUDIO_SODIUM_ROOT}"
        PATH_SUFFIXES lib lib64)
    if(NOT (DUSKSTUDIO_SODIUM_INCLUDE_DIR AND DUSKSTUDIO_SODIUM_STATIC_LIBRARY))
        message(FATAL_ERROR
            "Static libsodium is required for signed SFZ catalogs here. "
            "Build it for the target platform and set "
            "DUSKSTUDIO_SODIUM_ROOT to its installation prefix.")
    endif()
    target_include_directories(dusk_sodium SYSTEM INTERFACE
        "${DUSKSTUDIO_SODIUM_INCLUDE_DIR}")
    target_link_libraries(dusk_sodium INTERFACE
        "${DUSKSTUDIO_SODIUM_STATIC_LIBRARY}")
    message(STATUS "libsodium: ${DUSKSTUDIO_SODIUM_STATIC_LIBRARY} (static)")
else()
    # vcpkg's config file expects variables supplied by its toolchain. The
    # Windows workflows intentionally pass only the installed static prefix,
    # so they use the direct lookup below rather than creating an imported
    # target with no location.
    if(DEFINED VCPKG_TARGET_TRIPLET AND DEFINED _VCPKG_INSTALLED_DIR)
        find_package(unofficial-sodium CONFIG QUIET)
    endif()
    if(TARGET unofficial-sodium::sodium)
        target_link_libraries(dusk_sodium INTERFACE unofficial-sodium::sodium)
        message(STATUS "libsodium: config package")
    else()
        find_path(DUSKSTUDIO_SODIUM_INCLUDE_DIR sodium.h
            HINTS "${DUSKSTUDIO_SODIUM_ROOT}"
            PATH_SUFFIXES include)
        find_library(DUSKSTUDIO_SODIUM_LIBRARY NAMES sodium libsodium
            HINTS "${DUSKSTUDIO_SODIUM_ROOT}"
            PATH_SUFFIXES lib lib64)
        if(NOT (DUSKSTUDIO_SODIUM_INCLUDE_DIR AND DUSKSTUDIO_SODIUM_LIBRARY))
            message(FATAL_ERROR
                "libsodium development files are required for signed SFZ catalogs. "
                "Ubuntu/Debian: install libsodium-dev. Windows: install the vcpkg manifest. "
                "For a custom prefix, set DUSKSTUDIO_SODIUM_ROOT.")
        endif()
        target_include_directories(dusk_sodium SYSTEM INTERFACE
            "${DUSKSTUDIO_SODIUM_INCLUDE_DIR}")
        target_link_libraries(dusk_sodium INTERFACE "${DUSKSTUDIO_SODIUM_LIBRARY}")
        message(STATUS "libsodium: ${DUSKSTUDIO_SODIUM_LIBRARY}")
    endif()
endif()

target_sources(DuskStudio PRIVATE
    src/engine/sfz/SfzCatalog.cpp
    src/engine/sfz/SfzCatalogEnvelope.cpp
    src/engine/sfz/SfzTransfer.cpp
    src/engine/sfz/SfzDirectoryLease.cpp
    src/engine/sfz/SfzArtworkCache.cpp
    src/engine/sfz/SfzArchive.cpp
    src/engine/sfz/SfzPathPolicy.cpp
    src/engine/sfz/SfzProvider.cpp
    src/engine/sfz/SfzPackStore.cpp
    src/engine/sfz/SfzPackIntegrity.cpp
    src/engine/sfz/SfzPackIndex.cpp
    src/engine/sfz/SfzLibraryLocations.cpp
    src/engine/sfz/SfzLibraryService.cpp)
include(cmake/SfzDependencies.cmake)
target_link_libraries(DuskStudio PRIVATE dusk_sfz_dependencies)

# DeviceManager backing: Linux uses the native orchestrator (owns the device
# types, drives open/start/stop/close and the callback fan-out itself); macOS /
# Windows keep the JUCE-wrapped implementation. Same public dusk API either way.
target_sources(DuskStudio PRIVATE
    src/engine/device/DeviceStateBlob.cpp)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_sources(DuskStudio PRIVATE src/engine/device/DeviceManager.cpp)
else()
    target_sources(DuskStudio PRIVATE src/engine/device/DeviceManagerJuce.cpp)
endif()
if(APPLE)
    target_sources(DuskStudio PRIVATE src/engine/device/MicrophoneAccess_Mac.mm)
    target_link_libraries(DuskStudio PRIVATE "-framework AVFoundation")
endif()

# Cross-platform window-management primitives. One implementation per
# platform; callsites #include only PlatformWindowing.h and stay
# platform-agnostic.
if(APPLE)
    target_sources(DuskStudio PRIVATE src/ui/PlatformWindowing_Mac.mm)
elseif(WIN32)
    target_sources(DuskStudio PRIVATE src/ui/PlatformWindowing_Windows.cpp)
else()
    target_sources(DuskStudio PRIVATE src/ui/PlatformWindowing_Linux.cpp)
endif()

# ASIO (Windows only). Steinberg's ASIO SDK can't be bundled because of its
# licence, so the build looks for the SDK on disk. Resolution order:
#   1. -DASIOSDK_PATH=<dir>           (CMake cache override)
#   2. $ASIOSDK_PATH environment var  (CI / shell config)
#   3. sibling directory ../asiosdk   (mirrors the JUCE / plugins pattern)
# The SDK's `common/` folder must contain iasiodrv.h. When found, JUCE_ASIO
# is set so juce_audio_devices' juce_ASIO_windows.cpp compiles in the
# driver class; the AudioEngine then registers ASIO ahead of WASAPI so it
# becomes the default backend (see AudioEngine ctor).
#
# ASIO is the only low-latency path JUCE offers on Windows (no WDM-KS), so
# every Windows build requires it. There is deliberately no WASAPI-only build
# escape hatch: a developer build that cannot exercise the production audio
# backend is not a valid Dusk Studio build.
if(WIN32)
    # Give stale scripts and caches a direct explanation instead of silently
    # ignoring their former opt-out variable.
    if(DEFINED DUSKSTUDIO_REQUIRE_ASIO
       AND NOT DUSKSTUDIO_REQUIRE_ASIO STREQUAL "ON")
        message(FATAL_ERROR
            "DUSKSTUDIO_REQUIRE_ASIO can no longer disable ASIO. "
            "Every Windows build requires the ASIO SDK.")
    endif()

    set(_asio_candidate "")
    if(DEFINED ASIOSDK_PATH AND EXISTS "${ASIOSDK_PATH}/common/iasiodrv.h")
        set(_asio_candidate "${ASIOSDK_PATH}")
    elseif(DEFINED ENV{ASIOSDK_PATH} AND EXISTS "$ENV{ASIOSDK_PATH}/common/iasiodrv.h")
        set(_asio_candidate "$ENV{ASIOSDK_PATH}")
    elseif(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../asiosdk/common/iasiodrv.h")
        set(_asio_candidate "${CMAKE_CURRENT_SOURCE_DIR}/../asiosdk")
    endif()

    if(NOT "${_asio_candidate}" STREQUAL "")
        set(DUSKSTUDIO_RESOLVED_ASIO_SDK_PATH "${_asio_candidate}"
            CACHE INTERNAL "Resolved ASIO SDK path used by Dusk Studio" FORCE)
        message(STATUS "Dusk Studio: ASIO SDK found at ${_asio_candidate} - enabling JUCE_ASIO")
        target_include_directories(DuskStudio PRIVATE "${_asio_candidate}/common")
        target_compile_definitions(DuskStudio PRIVATE JUCE_ASIO=1)
    else()
        message(FATAL_ERROR
            "Dusk Studio: ASIO SDK is required for this build but was not found.\n"
            "  Windows builds without ASIO are not supported.\n"
            "  Fix one of:\n"
            "    - download Steinberg's ASIO SDK and pass -DASIOSDK_PATH=<dir> (its common/ must hold iasiodrv.h)\n"
            "    - set the ASIOSDK_PATH environment variable, or place the SDK at ../asiosdk")
    endif()
endif()

# Dusk Studio-owned ALSA backend - a dusk device::IODevice + IODeviceType pair
# written from scratch using Ardour's libs/backends/alsa/ as a reference for
# patterns (xrun recovery, sw_params choices, format priority, channel-mask
# handling) but with no copied code. Replaces JUCE's stock ALSA backend,
# which is structurally insufficient for hardware-direct studio use across
# the long tail of audio interfaces.
#
# Linux-only: the implementation depends on <alsa/asoundlib.h>. macOS and
# Windows builds skip it and fall back to the audio backends JUCE provides
# (CoreAudio / WASAPI). Registration in DeviceManager is similarly guarded
# by DUSKSTUDIO_HAS_ALSA.
if(UNIX AND NOT APPLE)
    target_sources(DuskStudio PRIVATE
        src/engine/alsa/AlsaAudioIODevice.cpp
        src/engine/alsa/AlsaAudioIODeviceType.cpp
        src/engine/alsa/AlsaPerformanceTest.cpp
        # Native ALSA-seq MIDI backend (snd_seq_*, same libasound as the audio
        # backend) - what the MIDI device seam runs on here.
        src/engine/midi/AlsaSeqMidi.cpp
        src/ui/KeyboardStateLinux.cpp)
    target_link_libraries(DuskStudio PRIVATE asound X11 ${CMAKE_DL_LIBS})  # X11/dl: clap host + windowing
    target_compile_definitions(DuskStudio PRIVATE DUSKSTUDIO_HAS_ALSA=1)

    # DSP workers that RLIMIT_RTPRIO keeps off SCHED_RR ask RTKit over the
    # system bus, as PipeWire's own data thread does. Without the libdbus
    # development files they fall back to a nice level alone.
    target_sources(DuskStudio PRIVATE src/engine/RealtimeKit.cpp)
    find_package(PkgConfig QUIET)
    if(PkgConfig_FOUND)
        pkg_check_modules(DUSKSTUDIO_DBUS IMPORTED_TARGET dbus-1)
    endif()
    if(DUSKSTUDIO_DBUS_FOUND)
        target_link_libraries(DuskStudio PRIVATE PkgConfig::DUSKSTUDIO_DBUS)
        target_compile_definitions(DuskStudio PRIVATE DUSKSTUDIO_HAS_RTKIT=1)
    else()
        message(STATUS "Dusk Studio: dbus-1 not found - DSP workers without RLIMIT_RTPRIO get no RTKit realtime")
    endif()
endif()

# The DSP worker pool reads the device's IO workgroup through the HAL.
if(APPLE)
    target_link_libraries(DuskStudio PRIVATE "-framework CoreAudio")
endif()

option(DUSKSTUDIO_NATIVE_COREMIDI "Use the native CoreMIDI device backend on macOS" OFF)
if(DUSKSTUDIO_NATIVE_COREMIDI AND NOT APPLE)
    message(FATAL_ERROR "DUSKSTUDIO_NATIVE_COREMIDI requires macOS")
endif()

if(DUSKSTUDIO_NATIVE_COREMIDI)
    target_compile_definitions(DuskStudio PRIVATE DUSKSTUDIO_HAS_NATIVE_COREMIDI=1)
elseif(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_sources(DuskStudio PRIVATE src/engine/midi/JuceMidiBackend.cpp)
endif()

if(APPLE)
    add_library(dusk-coremidi STATIC src/engine/midi/CoreMidiBackend.mm)
    target_compile_features(dusk-coremidi PUBLIC cxx_std_17)
    set_target_properties(dusk-coremidi PROPERTIES OBJCXX_STANDARD 17 OBJCXX_STANDARD_REQUIRED ON)
    target_include_directories(dusk-coremidi PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_compile_options(dusk-coremidi PRIVATE -Wall -Wextra -Wpedantic -fblocks)
    target_link_libraries(dusk-coremidi PUBLIC "-framework CoreMIDI" "-framework CoreFoundation")
    target_link_libraries(DuskStudio PRIVATE dusk-coremidi)
endif()

# Dusk Studio-owned native PipeWire backend - a dusk device::IODevice +
# IODeviceType pair speaking libpipewire directly (single pw_filter node),
# replacing JUCE's JACK-over-pipewire-jack path. Correct graph latency, native
# node naming, one fewer shim on the Linux #1 audio path. Linux-only, and only
# when the dev libs are present (as with the LV2 host); registration in
# AudioEngine is guarded by DUSKSTUDIO_HAS_PIPEWIRE.
if(UNIX AND NOT APPLE AND PIPEWIRE_FOUND)
    target_sources(DuskStudio PRIVATE
        src/engine/pipewire/PipeWireAudioIODevice.cpp
        src/engine/pipewire/PipeWireAudioIODeviceType.cpp)
    target_link_libraries(DuskStudio PRIVATE PkgConfig::PIPEWIRE)
    target_compile_definitions(DuskStudio PRIVATE DUSKSTUDIO_HAS_PIPEWIRE=1)
endif()

# Shared native-host layer (format-agnostic). Unconditional: the built-in unit
# rung is always compiled in, so every platform reaches the insert adapter
# whether or not a third-party host format is enabled.
target_sources(DuskStudio PRIVATE src/engine/hosting/InsertAdapter.cpp)

# Native macOS Audio Unit host. Registry discovery is metadata-only (no child
# scanner needed); instantiation, rendering, state, and Cocoa views use the
# platform AudioComponent/AudioUnit APIs directly.
if(DUSKSTUDIO_NATIVE_AU)
    target_sources(DuskStudio PRIVATE
        src/engine/au/AuBundle.cpp
        src/engine/au/AuHost.cpp
        src/engine/au/AuInstance.cpp
        src/engine/au/AuScanner.cpp
        src/engine/au/AuEditor.mm)
    find_library(DUSKSTUDIO_AUDIOTOOLBOX_FRAMEWORK AudioToolbox REQUIRED)
    find_library(DUSKSTUDIO_AUDIOUNIT_FRAMEWORK AudioUnit REQUIRED)
    find_library(DUSKSTUDIO_AU_COCOA_FRAMEWORK Cocoa REQUIRED)
    target_link_libraries(DuskStudio PRIVATE
        ${DUSKSTUDIO_AUDIOTOOLBOX_FRAMEWORK}
        ${DUSKSTUDIO_AUDIOUNIT_FRAMEWORK}
        ${DUSKSTUDIO_AU_COCOA_FRAMEWORK})
    target_compile_definitions(DuskStudio PRIVATE DUSKSTUDIO_HAS_NATIVE_AU=1)
endif()

# JUCE's AU format (JUCE_PLUGINHOST_AU, set on Darwin below) uses CoreAudioKit's
# AUGenericView whether or not the native AU host is built.
if(APPLE)
    find_library(DUSKSTUDIO_COREAUDIOKIT_FRAMEWORK CoreAudioKit REQUIRED)
    target_link_libraries(DuskStudio PRIVATE ${DUSKSTUDIO_COREAUDIOKIT_FRAMEWORK})
endif()

# The format-neutral Cocoa/X11 component bridge is already part of the
# de-JUCE allowlist. Build it once when either of its native editor backends is
# enabled rather than adding another GUI-coupled source file for Audio Units.
if(DUSKSTUDIO_NATIVE_AU OR DUSKSTUDIO_NATIVE_VST3)
    target_sources(DuskStudio PRIVATE src/ui/Vst3PluginEditorComponent.cpp)
endif()

# Native CLAP host, gated by DUSKSTUDIO_NATIVE_CLAP. DUSKSTUDIO_HAS_NATIVE_CLAP
# guards every conditional native-host path in the source.
if(DUSKSTUDIO_NATIVE_CLAP)
    if(DUSKSTUDIO_BUILD_TESTS)
        # Shared by the native-slot unit tests and the full-engine self-test.
        add_library(dusk-studio-multi-bus-clap-fixture MODULE
            tests/fixtures/multi_bus_clap.cpp)
        set_target_properties(dusk-studio-multi-bus-clap-fixture PROPERTIES
            PREFIX ""
            SUFFIX ".clap")
        target_compile_features(dusk-studio-multi-bus-clap-fixture PRIVATE cxx_std_17)
        target_include_directories(dusk-studio-multi-bus-clap-fixture PRIVATE
            ${CMAKE_SOURCE_DIR}/external/clap/include)
    endif()

    target_sources(DuskStudio PRIVATE
        src/engine/clap/ClapBundle.cpp
        src/engine/clap/ClapHost.cpp
        src/engine/clap/ClapInstance.cpp
        src/engine/clap/ClapScanner.cpp
        src/ui/ClapPluginEditorComponent.cpp)
    if(APPLE)
        target_sources(DuskStudio PRIVATE src/engine/clap/ClapEditor_Mac.mm)
    elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        target_sources(DuskStudio PRIVATE src/engine/clap/ClapEditor.cpp)
    elseif(WIN32)
        target_sources(DuskStudio PRIVATE src/engine/clap/ClapEditor_Win.cpp)
    endif()
    target_compile_definitions(DuskStudio PRIVATE DUSKSTUDIO_HAS_NATIVE_CLAP=1)
endif()

# Native LV2 host — lilv (discovery/instantiation) + suil (UI embed), both ISC.
# Gated by DUSKSTUDIO_NATIVE_LV2 (ON on Linux/macOS when the dev libs are present).
if(DUSKSTUDIO_NATIVE_LV2)
    target_sources(DuskStudio PRIVATE
        src/engine/lv2/Lv2Bundle.cpp
        src/engine/lv2/Lv2Instance.cpp
        src/engine/lv2/Lv2Scanner.cpp
        src/engine/lv2/Lv2Worker.cpp
        src/ui/Lv2PluginEditorComponent.cpp)
    if(APPLE)
        target_sources(DuskStudio PRIVATE src/engine/lv2/Lv2Editor_Mac.mm)
    elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        target_sources(DuskStudio PRIVATE src/engine/lv2/Lv2Editor.cpp)
    endif()
    target_link_libraries(DuskStudio PRIVATE PkgConfig::LILV PkgConfig::SUIL PkgConfig::LV2)
    target_compile_definitions(DuskStudio PRIVATE DUSKSTUDIO_HAS_NATIVE_LV2=1)
endif()

# Native VST3 host — the Steinberg SDK's hosting subset compiled as a private
# static lib (the SDK's own CMake pulls vstgui and plugin-side machinery a host
# never needs). SYSTEM includes + -w keep third-party code out of our -Werror
# surface; the SDK requires exactly one of DEVELOPMENT/RELEASE defined.
if(DUSKSTUDIO_NATIVE_VST3)
    set(VST3SDK_DIR ${CMAKE_CURRENT_SOURCE_DIR}/external/vst3sdk)
    add_library(dusk-vst3-hosting STATIC
        ${VST3SDK_DIR}/pluginterfaces/base/conststringtable.cpp
        ${VST3SDK_DIR}/pluginterfaces/base/coreiids.cpp
        ${VST3SDK_DIR}/pluginterfaces/base/funknown.cpp
        ${VST3SDK_DIR}/pluginterfaces/base/ustring.cpp
        ${VST3SDK_DIR}/base/source/baseiids.cpp
        ${VST3SDK_DIR}/base/source/fbuffer.cpp
        ${VST3SDK_DIR}/base/source/fdebug.cpp
        ${VST3SDK_DIR}/base/source/fdynlib.cpp
        ${VST3SDK_DIR}/base/source/fobject.cpp
        ${VST3SDK_DIR}/base/source/fstreamer.cpp
        ${VST3SDK_DIR}/base/source/fstring.cpp
        ${VST3SDK_DIR}/base/source/timer.cpp
        ${VST3SDK_DIR}/base/source/updatehandler.cpp
        ${VST3SDK_DIR}/base/thread/source/fcondition.cpp
        ${VST3SDK_DIR}/base/thread/source/flock.cpp
        ${VST3SDK_DIR}/public.sdk/source/common/commoniids.cpp
        ${VST3SDK_DIR}/public.sdk/source/vst/vstinitiids.cpp
        ${VST3SDK_DIR}/public.sdk/source/common/commonstringconvert.cpp
        ${VST3SDK_DIR}/public.sdk/source/common/memorystream.cpp
        ${VST3SDK_DIR}/public.sdk/source/vst/hosting/connectionproxy.cpp
        ${VST3SDK_DIR}/public.sdk/source/vst/hosting/eventlist.cpp
        ${VST3SDK_DIR}/public.sdk/source/vst/hosting/hostclasses.cpp
        ${VST3SDK_DIR}/public.sdk/source/vst/hosting/module.cpp
        ${VST3SDK_DIR}/public.sdk/source/vst/hosting/parameterchanges.cpp
        ${VST3SDK_DIR}/public.sdk/source/vst/hosting/pluginterfacesupport.cpp
        ${VST3SDK_DIR}/public.sdk/source/vst/hosting/plugprovider.cpp
        ${VST3SDK_DIR}/public.sdk/source/vst/hosting/processdata.cpp
        ${VST3SDK_DIR}/public.sdk/source/vst/utility/stringconvert.cpp)
    if(APPLE)
        set(VST3SDK_MACOS_SOURCES
            ${VST3SDK_DIR}/public.sdk/source/common/threadchecker_mac.mm
            ${VST3SDK_DIR}/public.sdk/source/vst/hosting/module_mac.mm)
        target_sources(dusk-vst3-hosting PRIVATE ${VST3SDK_MACOS_SOURCES})
        set_source_files_properties(${VST3SDK_MACOS_SOURCES}
            PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
        find_library(DUSKSTUDIO_COCOA_FRAMEWORK Cocoa REQUIRED)
        find_library(DUSKSTUDIO_COREFOUNDATION_FRAMEWORK CoreFoundation REQUIRED)
        target_link_libraries(dusk-vst3-hosting PUBLIC
            ${DUSKSTUDIO_COCOA_FRAMEWORK}
            ${DUSKSTUDIO_COREFOUNDATION_FRAMEWORK})
    elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        target_sources(dusk-vst3-hosting PRIVATE
            ${VST3SDK_DIR}/public.sdk/source/common/threadchecker_linux.cpp
            ${VST3SDK_DIR}/public.sdk/source/vst/hosting/module_linux.cpp)
    elseif(WIN32)
        target_sources(dusk-vst3-hosting PRIVATE
            ${VST3SDK_DIR}/public.sdk/source/common/threadchecker_win32.cpp
            ${VST3SDK_DIR}/public.sdk/source/vst/hosting/module_win32.cpp)
    endif()
    target_include_directories(dusk-vst3-hosting SYSTEM PUBLIC ${VST3SDK_DIR})
    target_compile_definitions(dusk-vst3-hosting PUBLIC
        $<$<CONFIG:Debug>:DEVELOPMENT=1>
        $<$<NOT:$<CONFIG:Debug>>:RELEASE=1>)
    target_compile_options(dusk-vst3-hosting PRIVATE
        "$<$<COMPILE_LANG_AND_ID:CXX,MSVC>:/w>"
        "$<$<COMPILE_LANG_AND_ID:CXX,AppleClang,Clang,GNU>:-w>"
        "$<$<COMPILE_LANG_AND_ID:OBJCXX,AppleClang,Clang,GNU>:-w>")
    target_link_libraries(dusk-vst3-hosting PUBLIC ${CMAKE_DL_LIBS})
    target_sources(DuskStudio PRIVATE
        src/engine/vst3/Vst3Bundle.cpp
        src/engine/vst3/Vst3HostContext.cpp
        src/engine/vst3/Vst3Instance.cpp
        src/engine/vst3/Vst3Scanner.cpp)
    if(APPLE)
        target_sources(DuskStudio PRIVATE src/engine/vst3/Vst3Editor_Mac.mm)
    elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        target_sources(DuskStudio PRIVATE src/engine/vst3/Vst3Editor.cpp)
    elseif(WIN32)
        target_sources(DuskStudio PRIVATE src/engine/vst3/Vst3Editor_Win.cpp)
    endif()
    target_link_libraries(DuskStudio PRIVATE dusk-vst3-hosting)
    target_compile_definitions(DuskStudio PRIVATE DUSKSTUDIO_HAS_NATIVE_VST3=1)
endif()

# Optional MP3 bounce via libmp3lame (LAME). Detected at configure time on every
# OS; when absent the MP3 export option is hidden and bounces stay WAV-only.
# Install: libmp3lame-devel (openSUSE) / libmp3lame-dev (Debian) /
# scripts/build-macos-runtime-deps.sh on macOS / vcpkg on Windows (vcpkg.json
# declares it).
# The config package comes first because vcpkg's x64-windows-static build names
# its archive libmp3lame-static.lib, which the plain name search never matches,
# and that archive also needs libmpghip-static.lib, which only the config
# target carries. Release and CI builds pass -DDUSKSTUDIO_REQUIRE_LAME=ON, so a
# runner without the encoder fails the configure instead of shipping WAV only.
# Both app and test targets link the resulting dusk_lame interface.
option(DUSKSTUDIO_REQUIRE_LAME "Fail the configure when libmp3lame is missing" OFF)
add_library(dusk_lame INTERFACE)
set(DUSKSTUDIO_HAS_LAME OFF)
find_package(mp3lame CONFIG QUIET)
if(mp3lame_FOUND AND TARGET mp3lame::mp3lame)
    target_link_libraries(dusk_lame INTERFACE mp3lame::mp3lame)
    set(DUSKSTUDIO_HAS_LAME ON)
    message(STATUS "MP3 bounce: libmp3lame config package (${mp3lame_DIR})")
else()
    find_path(LAME_INCLUDE_DIR NAMES lame/lame.h)
    find_library(LAME_LIBRARY NAMES mp3lame lame)
    if(LAME_INCLUDE_DIR AND LAME_LIBRARY)
        target_include_directories(dusk_lame INTERFACE "${LAME_INCLUDE_DIR}")
        target_link_libraries(dusk_lame INTERFACE "${LAME_LIBRARY}")
        set(DUSKSTUDIO_HAS_LAME ON)
        message(STATUS "MP3 bounce: libmp3lame found (${LAME_LIBRARY})")
    endif()
endif()
if(DUSKSTUDIO_HAS_LAME)
    target_compile_definitions(dusk_lame INTERFACE DUSKSTUDIO_HAS_LAME=1)
    target_link_libraries(DuskStudio PRIVATE dusk_lame)
elseif(DUSKSTUDIO_REQUIRE_LAME)
    message(FATAL_ERROR
        "MP3 bounce required (DUSKSTUDIO_REQUIRE_LAME=ON) but libmp3lame was not found. "
        "Linux: libmp3lame-dev. macOS: run scripts/build-macos-runtime-deps.sh "
        "<prefix> and configure with -DCMAKE_PREFIX_PATH=<prefix> and "
        "PKG_CONFIG_LIBDIR=<prefix>/lib/pkgconfig:<prefix>/share/pkgconfig "
        "(Homebrew builds target a newer macOS and fail packaging). Windows: vcpkg install "
        "--triplet x64-windows-static from the repo root (vcpkg.json declares it).")
else()
    message(STATUS "MP3 bounce: libmp3lame NOT found - MP3 export disabled (WAV only)")
endif()

# Out-of-process plugin hosting: shared IPC primitives + the parent-side
# connection class + a self-test driver. The dusk-studio-plugin-host
# child binary lives next to Dusk Studio in the build output.
#
# Supported platforms:
#   Linux   : memfd_create + futex + socketpair + SCM_RIGHTS
#   Windows : CreateFileMapping + inheritable events + named pipe
#   macOS   : shm_open + non-blocking pipes + socketpair + SCM_RIGHTS
#             (works at the release's macOS 11 deployment target; the pipes
#             replace the shared-address API that is available only on 14.4.)
# DUSKSTUDIO_HAS_OOP_PLUGINS gates every #if branch in PluginSlot that
# routes through RemotePluginConnection.
set(_duskstudio_oop_enabled FALSE)
if(UNIX AND NOT APPLE)
    set(_duskstudio_oop_enabled TRUE)
    set(_duskstudio_ipc_platform_sources
        src/engine/ipc/platform/IpcChannel_Linux.cpp
        src/engine/ipc/platform/IpcProcess_Linux.cpp
        src/engine/ipc/platform/IpcShm_Linux.cpp
        src/engine/ipc/platform/IpcSync_Linux.cpp)
    set(_duskstudio_ipc_child_platform_sources
        src/engine/ipc/platform/IpcChannel_Linux.cpp
        src/engine/ipc/platform/IpcShm_Linux.cpp
        src/engine/ipc/platform/IpcSync_Linux.cpp)
elseif(WIN32)
    set(_duskstudio_oop_enabled TRUE)
    set(_duskstudio_ipc_platform_sources
        src/engine/ipc/platform/IpcChannel_Windows.cpp
        src/engine/ipc/platform/IpcProcess_Windows.cpp
        src/engine/ipc/platform/IpcShm_Windows.cpp
        src/engine/ipc/platform/IpcSync_Windows.cpp)
    set(_duskstudio_ipc_child_platform_sources
        src/engine/ipc/platform/IpcChannel_Windows.cpp
        src/engine/ipc/platform/IpcShm_Windows.cpp
        src/engine/ipc/platform/IpcSync_Windows.cpp)
elseif(APPLE)
    set(_duskstudio_oop_enabled TRUE)
    set(_duskstudio_ipc_platform_sources
        src/engine/ipc/platform/IpcChannel_Mac.cpp
        src/engine/ipc/platform/IpcProcess_Mac.cpp
        src/engine/ipc/platform/IpcShm_Mac.cpp
        src/engine/ipc/platform/IpcSync_Mac.cpp)
    set(_duskstudio_ipc_child_platform_sources
        src/engine/ipc/platform/ChildAppKit_Mac.mm
        src/engine/ipc/platform/IpcChannel_Mac.cpp
        src/engine/ipc/platform/IpcShm_Mac.cpp
        src/engine/ipc/platform/IpcSync_Mac.cpp)
endif()

if(_duskstudio_oop_enabled)

    target_sources(DuskStudio PRIVATE
        src/engine/ipc/RemotePluginConnection.cpp
        src/engine/ipc/IpcSelfTest.cpp
        ${_duskstudio_ipc_platform_sources})
    target_compile_definitions(DuskStudio PRIVATE DUSKSTUDIO_HAS_OOP_PLUGINS=1)

    # dusk-studio-plugin-host is a JUCE console app so it can pull in the
    # AudioPluginFormatManager + AudioPluginInstance machinery and the
    # gui_extra modules for plugin-editor embedding.
    juce_add_console_app(dusk-studio-plugin-host
        PRODUCT_NAME "dusk-studio-plugin-host"
        COMPANY_NAME "Marc Korte"
        BUNDLE_ID    "audio.dusk.studio.pluginhost")
    target_sources(dusk-studio-plugin-host PRIVATE
        src/engine/ipc/PluginHostMain.cpp
        src/engine/ipc/PluginHostXErrors.cpp
        src/engine/JuceLv2TempFolders.cpp
        src/engine/PluginDescriptor.cpp
        src/engine/RealtimeScheduling.cpp
        src/foundation/MessageThread.cpp
        src/foundation/ThreadName.cpp
        ${_duskstudio_ipc_child_platform_sources})
    target_compile_features (dusk-studio-plugin-host PRIVATE cxx_std_17)
    target_compile_definitions (dusk-studio-plugin-host PRIVATE
        JUCE_PLUGINHOST_VST3=1
        JUCE_PLUGINHOST_LV2=1
        # Match the main app: the child must host/scan AU on macOS too,
        # otherwise --scan can't sandbox AudioUnit discovery there.
        JUCE_PLUGINHOST_AU=$<IF:$<PLATFORM_ID:Darwin>,1,0>
        $<$<BOOL:${DUSKSTUDIO_JUCE_HAS_FREE_ADD_FORMATS}>:DUSKSTUDIO_JUCE_HAS_FREE_ADD_FORMATS=1>
        JUCE_DONT_DECLARE_PROJECTINFO=1
        JUCE_USE_CURL=0
        JUCE_WEB_BROWSER=0)
    if(WIN32 AND DUSKSTUDIO_ENABLE_NATIVE_UI
       AND DUSKSTUDIO_WINDOWS_SOFTWARE_OPENGL_DIR)
        target_compile_definitions(dusk-studio-plugin-host PRIVATE
            DUSKSTUDIO_USE_WINDOWS_SOFTWARE_OPENGL=1)
    endif()
    target_link_libraries(dusk-studio-plugin-host PRIVATE
        juce::juce_audio_processors
        juce::juce_audio_formats
        juce::juce_audio_basics
        juce::juce_events
        juce::juce_core
        juce::juce_gui_basics
        juce::juce_graphics
        juce::juce_recommended_config_flags
        juce::juce_recommended_warning_flags)
    if(WIN32)
        # shell32: CommandLineToArgvW, which the child uses to read its own
        # arguments as UTF-16 instead of trusting the ANSI-converted argv.
        # bcrypt: BCryptGenRandom, referenced by the shared IPC channel source.
        target_link_libraries(dusk-studio-plugin-host PRIVATE shell32 bcrypt)
    elseif(UNIX AND NOT APPLE)
        # Xlib for the child's own X error handler; the framework loads the
        # same libX11 at runtime, so the handler covers its connection too.
        target_link_libraries(dusk-studio-plugin-host PRIVATE X11)
        # For the realtime CPU guard and the nice-level fallback. Built without
        # DUSKSTUDIO_HAS_RTKIT on purpose: RTKit serves a fixed number of
        # processes and threads per user, the app's own audio threads and
        # PipeWire draw on the same allowance, and a child per plug-in would
        # use it up. The child takes realtime only where RLIMIT_RTPRIO lets it.
        target_sources(dusk-studio-plugin-host PRIVATE src/engine/RealtimeKit.cpp)
    elseif(APPLE)
        find_library(DUSKSTUDIO_OOP_AUDIOUNIT_FRAMEWORK AudioUnit REQUIRED)
        find_library(DUSKSTUDIO_OOP_COREAUDIOKIT_FRAMEWORK CoreAudioKit REQUIRED)
        target_link_libraries(dusk-studio-plugin-host PRIVATE
            ${DUSKSTUDIO_OOP_AUDIOUNIT_FRAMEWORK}
            ${DUSKSTUDIO_OOP_COREAUDIOKIT_FRAMEWORK})
    endif()
    target_include_directories(dusk-studio-plugin-host PRIVATE src)
    target_include_directories(dusk-studio-plugin-host SYSTEM PRIVATE external/json)
    # Native-format discovery runs sandboxed through this child (--scan-native):
    # it needs each format's bundle loader, nothing else from the native hosts.
    if(DUSKSTUDIO_NATIVE_CLAP)
        target_sources(dusk-studio-plugin-host PRIVATE src/engine/clap/ClapBundle.cpp)
        target_include_directories(dusk-studio-plugin-host PRIVATE external/clap/include)
        target_compile_definitions(dusk-studio-plugin-host PRIVATE DUSKSTUDIO_HAS_NATIVE_CLAP=1)
    endif()
    if(DUSKSTUDIO_NATIVE_VST3)
        target_sources(dusk-studio-plugin-host PRIVATE src/engine/vst3/Vst3Bundle.cpp)
        target_link_libraries(dusk-studio-plugin-host PRIVATE dusk-vst3-hosting)
        target_compile_definitions(dusk-studio-plugin-host PRIVATE DUSKSTUDIO_HAS_NATIVE_VST3=1)
    endif()
    set_target_properties(dusk-studio-plugin-host PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "$<TARGET_FILE_DIR:DuskStudio>")
    add_dependencies(DuskStudio dusk-studio-plugin-host)
endif()

# Fail early with a clear message if the CLAP submodule wasn't checked out, rather
# than deep in a "clap/clap.h: No such file" compile error. Only the Linux host build
# compiles the CLAP sources, so only gate there.
if(DUSKSTUDIO_NATIVE_CLAP
   AND NOT EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/external/clap/include/clap/clap.h")
    message(FATAL_ERROR
        "CLAP headers missing at external/clap/include/clap/clap.h — "
        "run: git submodule update --init external/clap")
endif()

target_include_directories(DuskStudio PRIVATE
    src
    external/clap/include)    # CLAP C API (native plugin host)

# nlohmann/json single header (MIT) — de-JUCE JSON replacement for juce::var.
target_include_directories(DuskStudio SYSTEM PRIVATE external/json)

# pffft (FFTPACK license) — de-JUCE FFT backend behind dusk::audio::Fft.
# Shared by the app and the test target.
add_library(dusk-pffft OBJECT external/pffft/pffft.c)
target_include_directories(dusk-pffft SYSTEM PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/external/pffft")
target_compile_options(dusk-pffft PRIVATE "$<IF:$<C_COMPILER_ID:MSVC>,/w,-w>")
target_link_libraries(DuskStudio PRIVATE dusk-pffft)

if(DEFINED DUSK_PLUGINS_PATH)
    # Per-plugin DSP headers from the Dusk plugins repo at DONOR_REV. Each
    # plugin owns its DSP; Dusk Studio vendors:
    #   - shared-daf/dsp (FourKEQDSP, the 4K EQ 2 core every channel EQ
    #                 runs)
    #   - multi-q    (the channel Digital EQ and the master program EQ)
    # Every compressor is the Multi-Comp 2 built-in below.
    # SYSTEM include — vendored DSP headers carry benign warnings
    # (shadows, sign conversions) we don't own. Marking them SYSTEM
    # tells GCC/Clang to suppress those warnings on inclusion, which
    # lets DUSKSTUDIO_STRICT_WARNINGS=-Werror apply to Dusk Studio's own sources
    # without the vendored headers blocking the build.
    target_include_directories(DuskStudio SYSTEM PRIVATE
        "${DUSKSTUDIO_DONOR_SHARED_DIR}"
        "${DUSK_PLUGINS_PATH}/plugins/shared/AnalogEmulation"
        "${DUSKSTUDIO_DONOR_DSP_DIR}"
        "${DUSK_PLUGINS_PATH}/plugins/multi-q"
        "${DUSK_PLUGINS_PATH}/plugins/DuskVerb/src/dsp")

    # MasterTape.cpp, MultiCompStage.cpp and MultibandCompPresets.cpp live here
    # rather than in the main source list: they run the Tape Machine 2 and
    # Multi-Comp 2 built-ins below, which exist only under DUSK_PLUGINS_PATH.
    target_sources(DuskStudio PRIVATE
        src/dsp/ChannelDigitalEq.cpp
        src/dsp/MasterTape.cpp
        src/dsp/MultiCompStage.cpp
        src/dsp/MultibandCompPresets.cpp
        "${DUSKSTUDIO_DONOR_DSP_DIR}/FourKEQDSP.cpp")

    set(_multi_q_core "${DUSK_PLUGINS_PATH}/plugins/multi-q/core")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_multi_q_core}/MultiQDSP.cpp")
    file(READ "${_multi_q_core}/MultiQDSP.cpp" _channel_q_dsp)
    string(REPLACE "\r\n" "\n" _channel_q_dsp "${_channel_q_dsp}")
    foreach(_anchor
            "    matchProc.reset();"
            "            svfFilters[(size_t)(band - 1)].setCoeffs(c);"
            "        hpfFilter.co[(size_t)stage] = c;"
            "        lpfFilter.co[(size_t)stage] = c;")
        string(FIND "${_channel_q_dsp}" "${_anchor}" _found)
        if(_found LESS 0)
            message(FATAL_ERROR "The Multi-Q 2 core no longer matches its channel DSP profile: ${_anchor}")
        endif()
        # The channel never uses Match, which resets under a lock. The strip's
        # global oversampling can round low-frequency poles outside stability.
        if(_anchor STREQUAL "    matchProc.reset();")
            string(REPLACE "${_anchor}\n" "" _channel_q_dsp "${_channel_q_dsp}")
        else()
            string(REPLACE "${_anchor}" "        duskstudio::stabilizeDigitalEqFilter(c);\n${_anchor}"
                   _channel_q_dsp "${_channel_q_dsp}")
        endif()
    endforeach()
    set(_channel_q_source "${CMAKE_CURRENT_BINARY_DIR}/generated/channel-eq/MultiQDSP.cpp")
    file(CONFIGURE OUTPUT "${_channel_q_source}" CONTENT
        "#include \"dsp/ChannelDigitalEqStability.h\"\n${_channel_q_dsp}" @ONLY)
    add_library(dusk_multi_q_digital_dsp STATIC "${_channel_q_source}" "${_multi_q_core}/MultiQMatch.cpp")
    target_compile_features(dusk_multi_q_digital_dsp PRIVATE cxx_std_17)
    target_include_directories(dusk_multi_q_digital_dsp PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_include_directories(dusk_multi_q_digital_dsp SYSTEM PRIVATE
        "${_multi_q_core}" "${_multi_q_core}/.." "${DUSKSTUDIO_DONOR_DSP_DIR}")
    target_link_libraries(DuskStudio PRIVATE dusk_multi_q_digital_dsp)

    # DUSKSTUDIO_HAS_DUSK_DSP gates the donor's framework-era processors as
    # well as its cores.
    target_compile_definitions(DuskStudio PRIVATE DUSKSTUDIO_HAS_DUSK_DSP=1)

    # Built-in units that are Dusk's own DAF plug-ins, run in process. Each is a
    # static library of the plug-in, its DSP core and DAF's static-target entry
    # point, compiled against that plug-in's DafPluginInfo.h inside a DAF
    # namespace of its own, so no two of them share a DAF symbol. Its bridge in
    # src/engine/builtin/daf is the only Dusk code that sees DAF. It takes the
    # pinned shared DSP directory like every other core, so the program holds one
    # definition of each shared filter. STATIC_BUILD keeps DAF from defining a
    # DllMain or calling dladdr in an executable, and DUSK_CRASHLOG_NO_INSTALL
    # keeps the plug-in's crash handler out of Dusk Studio's process.
    #
    # The same sources build twice: once with the plug-in's editor and once
    # without. The editor drags in DGL and Dear ImGui, which a headless consumer
    # has no use for and the test binary already compiles for itself, so the
    # tests link the plain library and the app links the one with the editor.
    if(DUSKSTUDIO_DAF_SOURCE_DIR)
        set(_duskstudio_tape_echo_2_dir "${DUSK_PLUGINS_PATH}/plugins/tape-echo/daf-plugin")
        set(_duskstudio_duskverb_2_dir "${DUSK_PLUGINS_PATH}/plugins/DuskVerb/daf-plugin")
        set(_duskstudio_tape_machine_2_dir "${DUSK_PLUGINS_PATH}/plugins/TapeMachine/daf-plugin")
        set(_duskstudio_sunset_dir "${DUSK_PLUGINS_PATH}/plugins/sunset-circuits/daf-plugin")
        set(_duskstudio_multi_comp_2_dir "${DUSK_PLUGINS_PATH}/plugins/multi-comp/daf-plugin")
        if(NOT EXISTS "${_duskstudio_tape_echo_2_dir}/TapeEchoPlugin.cpp")
            message(FATAL_ERROR
                "Dusk plugins donor lacks the Tape Echo 2 plug-in; "
                "use the revision pinned by the build workflows")
        endif()
        if(NOT EXISTS "${_duskstudio_duskverb_2_dir}/DuskVerbPlugin.cpp")
            message(FATAL_ERROR
                "Dusk plugins donor lacks the DuskVerb 2 plug-in; "
                "use the revision pinned by the build workflows")
        endif()
        if(NOT EXISTS "${_duskstudio_tape_machine_2_dir}/TapeMachinePlugin.cpp")
            message(FATAL_ERROR
                "Dusk plugins donor lacks the Tape Machine 2 plug-in; "
                "use the revision pinned by the build workflows")
        endif()
        if(NOT EXISTS "${_duskstudio_sunset_dir}/MultiSynthPlugin.cpp")
            message(FATAL_ERROR
                "Dusk plugins donor lacks the Sunset Circuits plug-in; "
                "use the revision pinned by the build workflows")
        endif()
        # The mixer's compressors set each instance's channel layout and its
        # external key, and reset it on the audio thread, through the plug-in's
        # host access, which older Multi-Comp 2 releases lack.
        if(EXISTS "${_duskstudio_multi_comp_2_dir}/MultiCompAccess.hpp")
            file(STRINGS "${_duskstudio_multi_comp_2_dir}/MultiCompAccess.hpp"
                 _duskstudio_multi_comp_2_host_access REGEX "multiCompSetHostLayout")
            file(STRINGS "${_duskstudio_multi_comp_2_dir}/MultiCompAccess.hpp"
                 _duskstudio_multi_comp_2_host_reset REGEX "multiCompResetHost")
        endif()
        if(NOT EXISTS "${_duskstudio_multi_comp_2_dir}/MultiCompPlugin.cpp"
           OR NOT _duskstudio_multi_comp_2_host_access
           OR NOT _duskstudio_multi_comp_2_host_reset)
            message(FATAL_ERROR
                "Dusk plugins donor lacks the Multi-Comp 2 plug-in with host layout "
                "access and reset; use the revision pinned by the build workflows")
        endif()

        function(duskstudio_embed_font symbol ttf out)
            if(NOT EXISTS "${ttf}")
                message(FATAL_ERROR "duskstudio_embed_font(${symbol}): no such font file: ${ttf}")
            endif()
            get_filename_component(_fontDir "${out}" DIRECTORY)
            file(MAKE_DIRECTORY "${_fontDir}")
            get_filename_component(_fontName "${ttf}" NAME)
            file(READ "${ttf}" _fontHex HEX)
            file(SIZE "${ttf}" _fontSize)
            string(REGEX REPLACE "(..)" "0x\\1," _fontBytes "${_fontHex}")
            string(REGEX REPLACE "(0x..,0x..,0x..,0x..,0x..,0x..,0x..,0x..,0x..,0x..,0x..,0x..,0x..,0x..,0x..,0x..,)" "\\1\n  " _fontBytes "${_fontBytes}")
            file(WRITE "${out}.tmp"
"// Generated from ${_fontName}; SIL Open Font License 1.1.
static const unsigned char ${symbol}[] = {
  ${_fontBytes}
};
static const unsigned int ${symbol}_len = ${_fontSize}u;
")
            execute_process(COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${out}.tmp" "${out}")
            file(REMOVE "${out}.tmp")
        endfunction()

        function(duskstudio_add_daf_builtin_library
                 target withEditor pluginNamespace pluginDir bridgeSource)
            cmake_parse_arguments(BUILTIN "UI_ONLY" "UI_SOURCE"
                "DSP_SOURCES;INCLUDE_DIRS;COMPILE_DEFINITIONS" ${ARGN})
            if(BUILTIN_UNPARSED_ARGUMENTS)
                message(FATAL_ERROR
                    "duskstudio_add_daf_builtin_library(${target}): unknown arguments: "
                    "${BUILTIN_UNPARSED_ARGUMENTS}")
            endif()
            add_library("${target}" STATIC)
            if(NOT BUILTIN_UI_ONLY)
                target_sources("${target}" PRIVATE
                    "${DUSKSTUDIO_DAF_SOURCE_DIR}/daf/DafPluginMain.cpp"
                    ${BUILTIN_DSP_SOURCES}
                    "${bridgeSource}")
            endif()
            target_include_directories("${target}" SYSTEM PRIVATE
                "${pluginDir}"
                "${DUSK_PLUGINS_PATH}/plugins/shared-daf"
                "${DUSKSTUDIO_DONOR_DSP_DIR}"
                "${DUSKSTUDIO_DAF_SOURCE_DIR}/daf"
                ${BUILTIN_INCLUDE_DIRS})
            target_compile_definitions("${target}" PRIVATE
                "DAF_NAMESPACE=${pluginNamespace}"
                DAF_PLUGIN_TARGET_STATIC
                "DAF_PLUGIN_TARGET_STATIC_NAME=\"Dusk Studio\""
                STATIC_BUILD
                DUSK_CRASHLOG_NO_INSTALL
                ${BUILTIN_COMPILE_DEFINITIONS})
            target_compile_features("${target}" PRIVATE cxx_std_17)

            if(NOT withEditor)
                return()
            endif()
            if(NOT BUILTIN_UI_SOURCE)
                message(FATAL_ERROR
                    "duskstudio_add_daf_builtin_library(${target}): editor source missing")
            endif()

            # DAF's UI entry point and the plug-in's own editor, built against the
            # DGL and Dear ImGui the app already links so the editor and Dusk
            # Studio's own native views share one of each.
            target_sources("${target}" PRIVATE
                "${DUSKSTUDIO_DAF_SOURCE_DIR}/daf/DafUIMain.cpp"
                "${BUILTIN_UI_SOURCE}")
            if(APPLE)
                # DAF reads the display scale through a platform helper that its own
                # build adds beside the UI entry point. Elsewhere it is inside it.
                target_sources("${target}" PRIVATE
                    "${DUSKSTUDIO_DAF_SOURCE_DIR}/daf/DafUI_macOS.mm")
            endif()
            target_include_directories("${target}" SYSTEM PRIVATE
                "${DUSK_PLUGINS_PATH}/plugins/shared-daf/ui"
                "${DUSKSTUDIO_DAF_WIDGETS_SOURCE_DIR}/imgui"
                "${DUSKSTUDIO_DAF_WIDGETS_SOURCE_DIR}/dusk"
                "${DUSKSTUDIO_DAF_WIDGETS_SOURCE_DIR}/opengl")
            target_link_libraries("${target}" PRIVATE
                dusk_native_ui
                dgl-opengl3
                dgl-opengl3-definitions
                dgl-system-libs-definitions
                dgl-system-libs)
            target_compile_definitions("${target}" PRIVATE DUSKSTUDIO_DAF_UNIT_EDITOR=1)
        endfunction()

        # A plug-in's version is its own CMake project's, and its editor shows it.
        function(duskstudio_donor_project_version out dir project prefix)
            set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${dir}/CMakeLists.txt")
            file(STRINGS "${dir}/CMakeLists.txt" _project REGEX "^project\\(${project} ")
            if(NOT _project MATCHES "VERSION ([0-9]+)\\.([0-9]+)\\.([0-9]+)")
                message(FATAL_ERROR "Cannot read the ${project} version from the donor")
            endif()
            set(${out}
                ${prefix}_VERSION_MAJOR=${CMAKE_MATCH_1}
                ${prefix}_VERSION_MINOR=${CMAKE_MATCH_2}
                ${prefix}_VERSION_PATCH=${CMAKE_MATCH_3}
                PARENT_SCOPE)
        endfunction()

        function(duskstudio_replace_master_tube_text old new)
            string(FIND "${source}" "${old}" found)
            if(found LESS 0)
                message(FATAL_ERROR "The Multi-Q 2 editor no longer matches its Master Tube profile: ${old}")
            endif()
            string(REPLACE "${old}" "${new}" source "${source}")
            set(source "${source}" PARENT_SCOPE)
        endfunction()

        function(duskstudio_master_tube_ui out plugin_dir)
            set(input "${plugin_dir}/MultiQUI.cpp")
            set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${input}")
            file(READ "${input}" source)
            string(REPLACE "\r\n" "\n" source "${source}")
            # Build a restricted profile of the donor editor. Studio owns the
            # Master DSP, so only expose parameters with a live Master binding.
            duskstudio_replace_master_tube_text("#if DAF_PLUGIN_WANT_DIRECT_ACCESS" "#if 0")
            duskstudio_replace_master_tube_text(
                "#include \"MultiQAccess.hpp\"   // same-process meter/analyzer bridge (weak accessors)\n" "")
            duskstudio_replace_master_tube_text(
                "            values[i] = kMqParams[i].def;"
                "            values[i] = kMqParams[i].def;\n        values[kParamEqType] = kTubeModeIndex;")
            duskstudio_replace_master_tube_text(
                "if (index >= kParamCount) return;"
                "if (index >= kParamCount || index == kParamEqType) return;")
            duskstudio_replace_master_tube_text("bool tubeAnalyzer_ = true;" "bool tubeAnalyzer_ = false;")
            duskstudio_replace_master_tube_text(
                "        // analyzer HUD toggles (top-left interior, clear of the dB label column)."
                "#if 0\n        // analyzer HUD toggles (top-left interior, clear of the dB label column).")
            duskstudio_replace_master_tube_text(
                "        setGeometryConstraints(kMinWidth, kMinHeight, false);\n" "")
            duskstudio_replace_master_tube_text(
                "        drawEdgeMeters(dl, TGY0 + 2.f, kTrimStrip[3] - offset);"
                "")
            duskstudio_replace_master_tube_text(
                "    }\n\n    void drawTubeRack(ImDrawList* dl, bool progIn, bool midOn)"
                "#endif\n    }\n\n    void drawTubeRack(ImDrawList* dl, bool progIn, bool midOn)")
            duskstudio_replace_master_tube_text(
                [=[            tubeToggle(dl, "tprgin", 205.f, 414.f, "IN", progIn, true, [this] { toggleParam(kParamTubeEqProgramIn); });]=]
                "")
            duskstudio_replace_master_tube_text(
                [=[            static const char* const kDrive[] = { "0", "50", "100" };
            const float cx = 0.5f * (kTrimStrip[0] + kTrimStrip[2]);
            tubeKnob(dl, "tin",  kParamTubeEqInputGain,  cx, 306.f, kTubeTrimR, "INPUT",  kTrim, 3, 1.f, true, TubeKnobLook::nub);
            tubeKnob(dl, "tdrv", kParamTubeEqTubeDrive,  cx, 447.f, kTubeTrimR, "DRIVE",  kDrive, 3, 100.f, true, TubeKnobLook::nub);
            tubeKnob(dl, "tout", kParamTubeEqOutputGain, cx, 588.f, kTubeTrimR, "OUTPUT", kTrim, 3, 1.f, true, TubeKnobLook::nub);]=]
                [=[            const float cx = 0.5f * (kTrimStrip[0] + kTrimStrip[2]);
            tubeKnob(dl, "tout", kParamTubeEqOutputGain, cx, 355.f, kTubeTrimR, "OUTPUT", kTrim, 3, 1.f, true, TubeKnobLook::nub);]=])

            duskstudio_replace_master_tube_text(
                "class MultiQUI : public duskdaf::RestingEditor<UI>, public duskdaf::ParamHost"
                [=[namespace
{
    constexpr float kMasterTubeTopTrim = 44.f;
    constexpr float kMasterTubeBottomMargin = 12.f;
    constexpr float kMasterTubeControlBottom = kMidPlate[3];
    constexpr float kMasterTubeGraphBand = kTubeGraphBand;

    float masterTubeDesignHeight(bool graphShown)
    {
        const float bottom = kMasterTubeControlBottom - (graphShown ? 0.f : kMasterTubeGraphBand);
        return bottom - kMasterTubeTopTrim + kMasterTubeBottomMargin;
    }
}

class MultiQUI : public duskdaf::RestingEditor<UI>, public duskdaf::ParamHost]=])

            string(FIND "${source}" "    void onImGuiDisplay() override" frame_begin)
            string(FIND "${source}" "    // Control-area vertical remap" frame_end)
            if(frame_begin LESS 0 OR frame_end LESS_EQUAL frame_begin)
                message(FATAL_ERROR "The Multi-Q 2 editor no longer matches its Master Tube frame profile")
            endif()
            math(EXPR frame_length "${frame_end} - ${frame_begin}")
            string(SUBSTRING "${source}" ${frame_begin} ${frame_length} donor_frame)
            duskstudio_replace_master_tube_text("${donor_frame}" [=[    void onImGuiDisplay() override
    {
        auto* graphShown = static_cast<bool*>(getPluginInstancePointer());
        const bool graphVisible = graphShown != nullptr && *graphShown;
        const float h = masterTubeDesignHeight(graphVisible);
        const float winW = static_cast<float>(getWidth()), winH = static_cast<float>(getHeight());
        const float s = std::min(winW / kDesignW, winH / h);
        const ImVec2 origin((winW - kDesignW * s) * 0.5f, (winH - h * s) * 0.5f - kMasterTubeTopTrim * s);
        panel.begin(s, origin, labelFont, this);

        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.f);
        ImGui::SetNextWindowPos(ImVec2(0, 0));
        ImGui::SetNextWindowSize(ImVec2(winW, winH));
        ImGui::Begin("Master Tube", nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                     ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoScrollbar |
                     ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoBackground);
        ImDrawList* dl = ImGui::GetWindowDrawList();
        dl->AddRectFilled(ImVec2(0, 0), ImVec2(winW, winH), IM_COL32(30, 30, 33, 255));

        constexpr float toolbarBottom = kMasterTubeTopTrim + 38.f;
        dl->AddRectFilled(panel.P(0, kMasterTubeTopTrim), panel.P(kDesignW, toolbarBottom), IM_COL32(16, 17, 20, 255));
        dl->AddLine(panel.P(0, toolbarBottom), panel.P(kDesignW, toolbarBottom), IM_COL32(60, 64, 72, 255), s);
        panel.text(dl, 16.f, kMasterTubeTopTrim + 10.f, 16.f, IM_COL32(222, 225, 231, 255), "MASTER", -1, true);

        const float right = kDesignW - 16.f;
        const float buttonTop = kMasterTubeTopTrim + 6.f, buttonBottom = kMasterTubeTopTrim + 32.f;
        const char* graphLabel = graphVisible ? "HIDE GRAPH" : "SHOW GRAPH";
        const bool bypassed = values[kBypass] > 0.5f;
        const char* bypassLabel = bypassed ? "BYPASSED" : "BYPASS";
        const auto toggleGraphVisibility = [&]
        {
            if (graphShown != nullptr)
                *graphShown = !graphVisible;
        };
        if (rackButton(dl, "hidegraph", right - 276.f, right - 140.f, buttonTop, buttonBottom,
                       graphLabel, headerTheme::textSize))
            toggleGraphVisibility();
        if (rackButton(dl, "rackbypass", right - 92.f, right, buttonTop, buttonBottom,
                       bypassLabel, headerTheme::textSize, true, false, bypassed))
            toggleParam(kBypass);
        drawTube(dl, graphVisible);
        if (!ImGui::GetIO().WantTextInput && ImGui::IsKeyPressed(ImGuiKey_B, false))
            toggleParam(kBypass);
        ImGui::End();
        ImGui::PopStyleVar(2);
        textInputFocus.update(*this);
    }

]=])

            set(directory "${CMAKE_CURRENT_BINARY_DIR}/generated/master-tube-eq")
            file(MAKE_DIRECTORY "${directory}")
            set(output "${directory}/MultiQUI.cpp")
            file(WRITE "${output}.tmp" "${source}\n" [=[
#include "DafExporterBridge.hpp"

namespace duskstudio::builtin
{
std::pair<int, int> masterTubeEditorDesignSize (bool graphShown)
{
    return { static_cast<int> (DAF_NAMESPACE::kDesignW),
             static_cast<int> (DAF_NAMESPACE::masterTubeDesignHeight (graphShown)) };
}

std::unique_ptr<DafEditor> createMasterTubeEditor (
    std::uintptr_t parent, std::uint32_t width, std::uint32_t height,
    double scale, double sampleRate, bool& graphShown, DafEditorCallbacks callbacks)
{
    return std::make_unique<DAF_NAMESPACE::ExporterEditor> (
        std::move (callbacks), parent, sampleRate, &graphShown, width, height, scale);
}
}
]=])
            file(COPY_FILE "${output}.tmp" "${output}" ONLY_IF_DIFFERENT)
            file(REMOVE "${output}.tmp")

            configure_file("${plugin_dir}/DafPluginInfo.h" "${directory}/DafPluginInfo.h" COPYONLY)
            set(${out} "${output}" PARENT_SCOPE)
        endfunction()

        duskstudio_donor_project_version(_duskstudio_tape_echo_2_definitions
            "${_duskstudio_tape_echo_2_dir}" TapeEchoDAF TE2)
        set(_duskstudio_tape_echo_2_dsp_sources
            "${_duskstudio_tape_echo_2_dir}/TapeEchoPlugin.cpp"
            "${DUSK_PLUGINS_PATH}/plugins/tape-echo/core/TapeEchoDSP.cpp")
        set(_duskstudio_tape_echo_2_includes
            "${DUSK_PLUGINS_PATH}/plugins/tape-echo/core")
        duskstudio_add_daf_builtin_library(
            dusk_daf_tape_echo_2 OFF DuskTapeEcho2
            "${_duskstudio_tape_echo_2_dir}"
            "${CMAKE_CURRENT_SOURCE_DIR}/src/engine/builtin/daf/TapeEcho2.cpp"
            DSP_SOURCES ${_duskstudio_tape_echo_2_dsp_sources}
            INCLUDE_DIRS ${_duskstudio_tape_echo_2_includes}
            COMPILE_DEFINITIONS ${_duskstudio_tape_echo_2_definitions}
            UI_SOURCE "${_duskstudio_tape_echo_2_dir}/TapeEchoUI.cpp")

        duskstudio_donor_project_version(_duskstudio_tape_machine_2_definitions
            "${_duskstudio_tape_machine_2_dir}" TapeMachine2DAF TM2)
        set(_duskstudio_tape_machine_2_dsp_sources
            "${_duskstudio_tape_machine_2_dir}/TapeMachinePlugin.cpp"
            "${DUSK_PLUGINS_PATH}/plugins/TapeMachine/core/TapeMachineDSP.cpp"
            "${DUSK_PLUGINS_PATH}/plugins/TapeMachine/core/TapeMachineSwitcher.cpp")
        set(_duskstudio_tape_machine_2_includes
            "${DUSK_PLUGINS_PATH}/plugins/TapeMachine/core")
        duskstudio_add_daf_builtin_library(
            dusk_daf_tape_machine_2 OFF DuskTapeMachine2
            "${_duskstudio_tape_machine_2_dir}"
            "${CMAKE_CURRENT_SOURCE_DIR}/src/engine/builtin/daf/TapeMachine2.cpp"
            DSP_SOURCES ${_duskstudio_tape_machine_2_dsp_sources}
            INCLUDE_DIRS ${_duskstudio_tape_machine_2_includes}
            COMPILE_DEFINITIONS ${_duskstudio_tape_machine_2_definitions}
            UI_SOURCE "${_duskstudio_tape_machine_2_dir}/TapeMachineUI.cpp")

        # The plug-in's version is the default its own CMake falls back to; the
        # editor shows it.
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_duskstudio_sunset_dir}/CMakeLists.txt")
        file(STRINGS "${_duskstudio_sunset_dir}/CMakeLists.txt"
             _duskstudio_sunset_version REGEX "^set\\(SUNSETCIRCUITS_DEFAULT_VERSION ")
        if(NOT _duskstudio_sunset_version MATCHES "\"([0-9]+)\\.([0-9]+)\\.([0-9]+)\"")
            message(FATAL_ERROR "Cannot read the Sunset Circuits version from the donor")
        endif()
        set(_duskstudio_sunset_definitions
            SC_VERSION_MAJOR=${CMAKE_MATCH_1}
            SC_VERSION_MINOR=${CMAKE_MATCH_2}
            SC_VERSION_PATCH=${CMAKE_MATCH_3})
        set(_duskstudio_sunset_dsp_sources
            "${_duskstudio_sunset_dir}/MultiSynthPlugin.cpp"
            "${DUSK_PLUGINS_PATH}/plugins/sunset-circuits/core/MultiSynthDSP.cpp")
        set(_duskstudio_sunset_includes
            "${DUSK_PLUGINS_PATH}/plugins/sunset-circuits/core")
        duskstudio_add_daf_builtin_library(
            dusk_daf_sunset OFF DuskSunset
            "${_duskstudio_sunset_dir}"
            "${CMAKE_CURRENT_SOURCE_DIR}/src/engine/builtin/daf/Sunset.cpp"
            DSP_SOURCES ${_duskstudio_sunset_dsp_sources}
            INCLUDE_DIRS ${_duskstudio_sunset_includes}
            COMPILE_DEFINITIONS ${_duskstudio_sunset_definitions}
            UI_SOURCE "${_duskstudio_sunset_dir}/MultiSynthUI.cpp")

        set(_duskstudio_duskverb_2_engine_sources "")
        foreach(_verbSource IN ITEMS
                FDNReverb OctaveGEQDesign DattorroTank QuadTank SixAPTankEngine
                DiffusionStage DuskVerbEngine OutputDiffusion EarlyReflections
                SpringEngine NonLinearEngine ShimmerEngine DattorroPlateVintage
                ReverseRoomEngine VelvetTail)
            list(APPEND _duskstudio_duskverb_2_engine_sources
                "${DUSK_PLUGINS_PATH}/plugins/DuskVerb/src/dsp/${_verbSource}.cpp")
        endforeach()
        set(_duskstudio_duskverb_2_dsp_sources
            "${_duskstudio_duskverb_2_dir}/DuskVerbPlugin.cpp"
            "${DUSK_PLUGINS_PATH}/plugins/DuskVerb/core/DuskVerbDSP.cpp"
            "${DUSK_PLUGINS_PATH}/plugins/DuskVerb/core/DuskVerbPresetEngineConfig.cpp"
            "${DUSK_PLUGINS_PATH}/plugins/DuskVerb/core/dsp/NonLinBurstEngine.cpp"
            "${DUSK_PLUGINS_PATH}/plugins/DuskVerb/core/dsp/AuditoriumTail.cpp"
            "${DUSK_PLUGINS_PATH}/plugins/DuskVerb/core/dsp/SectionReverbEngine.cpp"
            ${_duskstudio_duskverb_2_engine_sources})
        set(_duskstudio_duskverb_2_generated_dir
            "${CMAKE_CURRENT_BINARY_DIR}/generated/duskverb-2")
        duskstudio_embed_font(kDvFontSemiBold
            "${DUSK_PLUGINS_PATH}/plugins/shared-daf/fonts/BarlowCondensed/BarlowCondensed-SemiBold.ttf"
            "${_duskstudio_duskverb_2_generated_dir}/DuskVerbFontSemiBold.inc")
        duskstudio_embed_font(kDvFontRegular
            "${DUSK_PLUGINS_PATH}/plugins/shared-daf/fonts/BarlowCondensed/BarlowCondensed-Regular.ttf"
            "${_duskstudio_duskverb_2_generated_dir}/DuskVerbFontRegular.inc")

        if(MSVC)
            set_property(SOURCE ${_duskstudio_duskverb_2_dsp_sources} APPEND PROPERTY
                COMPILE_OPTIONS
                "$<$<CONFIG:Release,RelWithDebInfo,MinSizeRel>:/O2>"
                "$<$<CONFIG:Release,RelWithDebInfo,MinSizeRel>:/fp:fast>")
            set_property(SOURCE "${_duskstudio_duskverb_2_dir}/DuskVerbPlugin.cpp"
                APPEND PROPERTY COMPILE_OPTIONS /fp:precise)
        else()
            set_property(SOURCE ${_duskstudio_duskverb_2_dsp_sources} APPEND PROPERTY
                COMPILE_OPTIONS
                "$<$<CONFIG:Release,RelWithDebInfo,MinSizeRel>:-O3>"
                "$<$<CONFIG:Release,RelWithDebInfo,MinSizeRel>:-ffast-math>")
            set_property(SOURCE "${_duskstudio_duskverb_2_dir}/DuskVerbPlugin.cpp"
                APPEND PROPERTY COMPILE_OPTIONS -fno-finite-math-only)
        endif()

        set(_duskstudio_duskverb_2_includes
            "${_duskstudio_duskverb_2_generated_dir}"
            "${DUSK_PLUGINS_PATH}/plugins/DuskVerb/core"
            "${DUSK_PLUGINS_PATH}/plugins/DuskVerb/src"
            "${DUSK_PLUGINS_PATH}/plugins/shared-daf/dsp"
            "${DUSK_PLUGINS_PATH}/plugins/shared-daf/ui")
        duskstudio_donor_project_version(_duskstudio_duskverb_2_version
            "${_duskstudio_duskverb_2_dir}" DuskVerb2DAF DUSKVERB2)
        set(_duskstudio_duskverb_2_definitions
            DGL_USE_FILE_BROWSER
            ${_duskstudio_duskverb_2_version})
        duskstudio_add_daf_builtin_library(
            dusk_daf_duskverb_2 OFF DuskVerb2
            "${_duskstudio_duskverb_2_dir}"
            "${CMAKE_CURRENT_SOURCE_DIR}/src/engine/builtin/daf/DuskVerb2.cpp"
            DSP_SOURCES ${_duskstudio_duskverb_2_dsp_sources}
            INCLUDE_DIRS ${_duskstudio_duskverb_2_includes}
            COMPILE_DEFINITIONS ${_duskstudio_duskverb_2_definitions}
            UI_SOURCE "${_duskstudio_duskverb_2_dir}/DuskVerbUI.cpp")
        set_target_properties(dusk_daf_duskverb_2 PROPERTIES UNITY_BUILD OFF)

        # Multi-Comp 2, the compressor of every channel strip, bus and the
        # master. It is not an insertable unit: the mixer holds its instances.
        # MULTICOMP2_EMBEDDED_UI builds the editor a host frames itself, and
        # must reach every source: DafPluginInfo.h reads it for the editor size.
        set(_duskstudio_multi_comp_2_dsp_sources
            "${_duskstudio_multi_comp_2_dir}/MultiCompPlugin.cpp"
            "${DUSK_PLUGINS_PATH}/plugins/multi-comp/core/MultiCompDSP.cpp")
        set(_duskstudio_multi_comp_2_generated_dir
            "${CMAKE_CURRENT_BINARY_DIR}/generated/multi-comp-2")
        duskstudio_embed_font(kMcFontSemiBold
            "${DUSK_PLUGINS_PATH}/plugins/shared-daf/fonts/BarlowCondensed/BarlowCondensed-SemiBold.ttf"
            "${_duskstudio_multi_comp_2_generated_dir}/MultiCompFontSemiBold.inc")
        duskstudio_embed_font(kMcFontRegular
            "${DUSK_PLUGINS_PATH}/plugins/shared-daf/fonts/BarlowCondensed/BarlowCondensed-Regular.ttf"
            "${_duskstudio_multi_comp_2_generated_dir}/MultiCompFontRegular.inc")
        set(_duskstudio_multi_comp_2_includes
            "${_duskstudio_multi_comp_2_generated_dir}"
            "${DUSK_PLUGINS_PATH}/plugins/multi-comp/core"
            "${DUSK_PLUGINS_PATH}/plugins/shared-daf/dsp"
            "${DUSK_PLUGINS_PATH}/plugins/shared-daf/ui")
        duskstudio_donor_project_version(_duskstudio_multi_comp_2_version
            "${_duskstudio_multi_comp_2_dir}" MultiComp2DAF MULTICOMP2)
        set(_duskstudio_multi_comp_2_definitions
            MULTICOMP2_EMBEDDED_UI=1
            MULTICOMP_FIXED_OPTO_CALIBRATION=1
            ${_duskstudio_multi_comp_2_version})
        duskstudio_add_daf_builtin_library(
            dusk_daf_multi_comp_2 OFF DuskMultiComp2
            "${_duskstudio_multi_comp_2_dir}"
            "${CMAKE_CURRENT_SOURCE_DIR}/src/engine/builtin/daf/MultiComp2.cpp"
            DSP_SOURCES ${_duskstudio_multi_comp_2_dsp_sources}
            INCLUDE_DIRS ${_duskstudio_multi_comp_2_includes}
            COMPILE_DEFINITIONS ${_duskstudio_multi_comp_2_definitions}
            UI_SOURCE "${_duskstudio_multi_comp_2_dir}/MultiCompUI.cpp")
        # The donor builds Multi-Comp 2 without contraction, so its DSP renders
        # the same bits on every platform, which its captured references assume.
        if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
            target_compile_options(dusk_daf_multi_comp_2 PRIVATE -ffp-contract=off)
        endif()

        if(TARGET dusk_native_ui)
            set(_multi_q_dir "${DUSK_PLUGINS_PATH}/plugins/multi-q")
            duskstudio_donor_project_version(_multi_q_version
                "${_multi_q_dir}/daf-plugin" MultiQ2DAF MQ2)
            include(cmake/MultiQChannelEditor.cmake)
            duskstudio_channel_eq_ui(_channel_eq_ui "${_multi_q_dir}/daf-plugin")
            duskstudio_add_daf_builtin_library(
                dusk_daf_channel_eq_ui ON DuskChannelEq
                "${_multi_q_dir}/daf-plugin" "" UI_ONLY
                INCLUDE_DIRS "${_multi_q_dir}" "${_multi_q_dir}/core" "${CMAKE_CURRENT_SOURCE_DIR}/src/engine/builtin/daf"
                COMPILE_DEFINITIONS ${_multi_q_version}
                UI_SOURCE "${_channel_eq_ui}")
            target_include_directories(DuskStudio SYSTEM PRIVATE "${_multi_q_dir}/daf-plugin")
            target_link_libraries(DuskStudio PRIVATE dusk_daf_channel_eq_ui)

            duskstudio_master_tube_ui(_master_tube_ui "${_multi_q_dir}/daf-plugin")
            get_filename_component(_master_tube_include "${_master_tube_ui}" DIRECTORY)
            duskstudio_add_daf_builtin_library(
                dusk_daf_master_tube_ui ON DuskMasterTube
                "${_master_tube_include}" "" UI_ONLY
                INCLUDE_DIRS "${_multi_q_dir}/daf-plugin" "${_multi_q_dir}/core"
                    "${CMAKE_CURRENT_SOURCE_DIR}/src/engine/builtin/daf"
                COMPILE_DEFINITIONS ${_multi_q_version}
                UI_SOURCE "${_master_tube_ui}")
            target_link_libraries(DuskStudio PRIVATE dusk_daf_master_tube_ui)
            duskstudio_add_daf_builtin_library(
                dusk_daf_tape_echo_2_ui ON DuskTapeEcho2
                "${_duskstudio_tape_echo_2_dir}"
                "${CMAKE_CURRENT_SOURCE_DIR}/src/engine/builtin/daf/TapeEcho2.cpp"
                DSP_SOURCES ${_duskstudio_tape_echo_2_dsp_sources}
                INCLUDE_DIRS ${_duskstudio_tape_echo_2_includes}
                COMPILE_DEFINITIONS ${_duskstudio_tape_echo_2_definitions}
                UI_SOURCE "${_duskstudio_tape_echo_2_dir}/TapeEchoUI.cpp")
            duskstudio_add_daf_builtin_library(
                dusk_daf_duskverb_2_ui ON DuskVerb2
                "${_duskstudio_duskverb_2_dir}"
                "${CMAKE_CURRENT_SOURCE_DIR}/src/engine/builtin/daf/DuskVerb2.cpp"
                DSP_SOURCES ${_duskstudio_duskverb_2_dsp_sources}
                INCLUDE_DIRS ${_duskstudio_duskverb_2_includes}
                COMPILE_DEFINITIONS ${_duskstudio_duskverb_2_definitions}
                UI_SOURCE "${_duskstudio_duskverb_2_dir}/DuskVerbUI.cpp")
            set_target_properties(dusk_daf_duskverb_2_ui PROPERTIES UNITY_BUILD OFF)
            include(cmake/MasterTapeEditor.cmake)
            duskstudio_master_tape_editor_ui(_master_tape_ui "${_duskstudio_tape_machine_2_dir}")
            duskstudio_add_daf_builtin_library(
                dusk_daf_tape_machine_2_ui ON DuskTapeMachine2
                "${_duskstudio_tape_machine_2_dir}"
                "${CMAKE_CURRENT_SOURCE_DIR}/src/engine/builtin/daf/TapeMachine2.cpp"
                DSP_SOURCES ${_duskstudio_tape_machine_2_dsp_sources}
                INCLUDE_DIRS ${_duskstudio_tape_machine_2_includes}
                    "${CMAKE_CURRENT_SOURCE_DIR}/src/engine/builtin/daf"
                COMPILE_DEFINITIONS ${_duskstudio_tape_machine_2_definitions}
                UI_SOURCE "${_master_tape_ui}")
            duskstudio_add_daf_builtin_library(
                dusk_daf_sunset_ui ON DuskSunset
                "${_duskstudio_sunset_dir}"
                "${CMAKE_CURRENT_SOURCE_DIR}/src/engine/builtin/daf/Sunset.cpp"
                DSP_SOURCES ${_duskstudio_sunset_dsp_sources}
                INCLUDE_DIRS ${_duskstudio_sunset_includes}
                COMPILE_DEFINITIONS ${_duskstudio_sunset_definitions}
                UI_SOURCE "${_duskstudio_sunset_dir}/MultiSynthUI.cpp")
            duskstudio_add_daf_builtin_library(
                dusk_daf_multi_comp_2_ui ON DuskMultiComp2
                "${_duskstudio_multi_comp_2_dir}"
                "${CMAKE_CURRENT_SOURCE_DIR}/src/engine/builtin/daf/MultiComp2.cpp"
                DSP_SOURCES ${_duskstudio_multi_comp_2_dsp_sources}
                INCLUDE_DIRS ${_duskstudio_multi_comp_2_includes}
                COMPILE_DEFINITIONS ${_duskstudio_multi_comp_2_definitions}
                UI_SOURCE "${_duskstudio_multi_comp_2_dir}/MultiCompUI.cpp")
            if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
                target_compile_options(dusk_daf_multi_comp_2_ui PRIVATE -ffp-contract=off)
            endif()
            target_link_libraries(DuskStudio PRIVATE
                dusk_daf_tape_echo_2_ui
                dusk_daf_duskverb_2_ui
                dusk_daf_tape_machine_2_ui
                dusk_daf_sunset_ui
                dusk_daf_multi_comp_2_ui)
            if(TARGET dusk-native-wayland-probe)
                target_compile_definitions(dusk-native-wayland-probe PRIVATE DUSK_NATIVE_PROBE_DAF=1)
                target_link_libraries(dusk-native-wayland-probe PRIVATE
                    dusk_daf_tape_echo_2_ui dusk_daf_duskverb_2_ui
                    dusk_daf_tape_machine_2_ui dusk_daf_sunset_ui
                    dusk_daf_multi_comp_2_ui)
            endif()
        else()
            target_link_libraries(DuskStudio PRIVATE
                dusk_daf_tape_echo_2
                dusk_daf_duskverb_2
                dusk_daf_tape_machine_2
                dusk_daf_sunset
                dusk_daf_multi_comp_2)
        endif()
        target_compile_definitions(DuskStudio PRIVATE DUSKSTUDIO_HAS_DAF_UNITS=1)
    else()
        # The master tape is Tape Machine 2, one of these plug-ins, so a donor
        # build without DAF has no master tape to build.
        message(FATAL_ERROR
            "The Dusk plugins donor needs DAF for its built-in plug-ins. Set "
            "-DDAF_PATH=/path/to/DAF, or clone it to ../DAF.")
    endif()
endif()

# Sfizz native sampler engine (BSD-2-Clause). Vendored as a git
# submodule under external/dusk-fizz; built as a static library so we
# don't ship a separate .so/.dylib + dlopen at startup. Library-only
# build: no JACK CLI, no MIDI-file renderer, no benchmarks/tests/demos.
# DuskMultisampleProcessor (src/engine/multisample/) wraps it as a
# native instrument rung (hosting::INativeInstance).
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/external/dusk-fizz/src/sfizz.h")
    set(SFIZZ_JACK      OFF CACHE BOOL "" FORCE)
    set(SFIZZ_RENDER    OFF CACHE BOOL "" FORCE)
    set(SFIZZ_BENCHMARKS OFF CACHE BOOL "" FORCE)
    set(SFIZZ_TESTS     OFF CACHE BOOL "" FORCE)
    set(SFIZZ_DEMOS     OFF CACHE BOOL "" FORCE)
    set(SFIZZ_DEVTOOLS  OFF CACHE BOOL "" FORCE)
    set(SFIZZ_SHARED    OFF CACHE BOOL "" FORCE)
    set(SFIZZ_USE_SNDFILE OFF CACHE BOOL "" FORCE)
    # We don't ship sfizz as an LV2 / VST3 plugin - just the library.
    set(SFIZZ_LV2  OFF CACHE BOOL "" FORCE)
    set(SFIZZ_VST3 OFF CACHE BOOL "" FORCE)
    set(SFIZZ_VST2 OFF CACHE BOOL "" FORCE)
    set(SFIZZ_AU   OFF CACHE BOOL "" FORCE)
    set(SFIZZ_GIT_SUBMODULE_CHECK OFF CACHE BOOL "" FORCE)

    # Configure-time patches against vendored sfizz v1.2.3. Re-applied
    # idempotently on every reconfigure so a `git submodule update`
    # that restores the upstream files doesn't break the build.
    #
    #   1) SfizzConfig.cmake: -mfpu=neon + -mfloat-abi=hard are armv7-
    #      only flags but sfizz's regex matches "arm.*" which includes
    #      arm64 (Apple Silicon + aarch64 Linux). Clang on arm64
    #      rejects both flags.
    #   2) atomic_queue.h: `Base::template do_pop_any` /
    #      `do_push_any` reference non-template members. Apple Clang 21
    #      promotes the resulting -Wmissing-template-arg-list-after-
    #      template-kw warning to an error.
    set(_duskstudio_sfizz_cfg
        "${CMAKE_CURRENT_SOURCE_DIR}/external/dusk-fizz/cmake/SfizzConfig.cmake")
    file(READ "${_duskstudio_sfizz_cfg}" _duskstudio_sfizz_cfg_src)
    string(REPLACE "elseif(PROJECT_SYSTEM_PROCESSOR MATCHES \"(arm.*)\")"
                   "elseif(PROJECT_SYSTEM_PROCESSOR MATCHES \"(arm.*)\" AND NOT PROJECT_SYSTEM_PROCESSOR MATCHES \"(aarch64|arm64)\")"
                   _duskstudio_sfizz_cfg_patched "${_duskstudio_sfizz_cfg_src}")
    if(NOT _duskstudio_sfizz_cfg_src STREQUAL _duskstudio_sfizz_cfg_patched)
        file(WRITE "${_duskstudio_sfizz_cfg}" "${_duskstudio_sfizz_cfg_patched}")
        message(STATUS "Dusk Studio: patched sfizz SfizzConfig.cmake (skip armv7 flags on arm64)")
    endif()
    unset(_duskstudio_sfizz_cfg_src)
    unset(_duskstudio_sfizz_cfg_patched)
    unset(_duskstudio_sfizz_cfg)

    set(_duskstudio_atomic_queue_hdr
        "${CMAKE_CURRENT_SOURCE_DIR}/external/dusk-fizz/external/atomic_queue/include/atomic_queue/atomic_queue.h")
    file(READ "${_duskstudio_atomic_queue_hdr}" _duskstudio_aq_src)
    string(REPLACE "Base::template do_pop_any("  "Base::do_pop_any("  _duskstudio_aq_patched "${_duskstudio_aq_src}")
    string(REPLACE "Base::template do_push_any(" "Base::do_push_any(" _duskstudio_aq_patched "${_duskstudio_aq_patched}")
    if(NOT _duskstudio_aq_src STREQUAL _duskstudio_aq_patched)
        file(WRITE "${_duskstudio_atomic_queue_hdr}" "${_duskstudio_aq_patched}")
        message(STATUS "Dusk Studio: patched sfizz atomic_queue.h (drop spurious template keyword)")
    endif()
    unset(_duskstudio_aq_src)
    unset(_duskstudio_aq_patched)
    unset(_duskstudio_atomic_queue_hdr)

    #   3) Voice.cpp: `0x1.fffffep-1` C99 hex-float literal. GCC 15
    #      rejects hex-float literals in -std=c++14 mode (sfizz pins
    #      that standard), reporting "exponent has no digits". The
    #      replacement decimal rounds back to exactly the same float
    #      (the IEEE single just below 1.0).
    set(_duskstudio_voice_cpp
        "${CMAKE_CURRENT_SOURCE_DIR}/external/dusk-fizz/src/sfizz/Voice.cpp")
    file(READ "${_duskstudio_voice_cpp}" _duskstudio_voice_src)
    string(REPLACE "0x1.fffffep-1" "0.99999994f"
                   _duskstudio_voice_patched "${_duskstudio_voice_src}")
    if(NOT _duskstudio_voice_src STREQUAL _duskstudio_voice_patched)
        file(WRITE "${_duskstudio_voice_cpp}" "${_duskstudio_voice_patched}")
        message(STATUS "Dusk Studio: patched sfizz Voice.cpp (replace C99 hex-float literal for GCC 15 -std=c++14)")
    endif()
    unset(_duskstudio_voice_src)
    unset(_duskstudio_voice_patched)
    unset(_duskstudio_voice_cpp)

    # Belt-and-suspenders integrity check: re-read after the patches
    # ran and abort configure if any anchor string is back to its
    # pre-patch form. Catches the case where a developer ran
    # `git submodule update` after configure (restoring upstream)
    # but didn't reconfigure - the build would otherwise fail later
    # with cryptic compile errors instead of a clear up-front message.
    file(READ "${CMAKE_CURRENT_SOURCE_DIR}/external/dusk-fizz/cmake/SfizzConfig.cmake" _dsk_chk_a)
    file(READ "${CMAKE_CURRENT_SOURCE_DIR}/external/dusk-fizz/external/atomic_queue/include/atomic_queue/atomic_queue.h" _dsk_chk_b)
    file(READ "${CMAKE_CURRENT_SOURCE_DIR}/external/dusk-fizz/src/sfizz/Voice.cpp" _dsk_chk_c)
    if(_dsk_chk_a MATCHES "elseif\\(PROJECT_SYSTEM_PROCESSOR MATCHES \"\\(arm\\.\\*\\)\"\\)\n[ \t]*add_compile_options\\(-mfpu=neon\\)"
       OR _dsk_chk_b MATCHES "Base::template do_pop_any"
       OR _dsk_chk_c MATCHES "0x1\\.fffffep-1")
        message(FATAL_ERROR
            "external/dusk-fizz patches missing - the submodule was likely "
            "restored by `git submodule update` after configure last ran. "
            "Re-run cmake configure (the patches re-apply automatically) "
            "before building.")
    endif()
    unset(_dsk_chk_a)
    unset(_dsk_chk_b)
    unset(_dsk_chk_c)

    add_subdirectory(external/dusk-fizz EXCLUDE_FROM_ALL)

    # sfizz asks for its debug prints in release builds too. They go to
    # std::cerr from the audio thread and the file loading threads with no lock
    # between them, so leave them to debug builds.
    foreach(_dsk_sfizz_target IN ITEMS sfizz_parser sfizz_messaging sfizz_internal)
        foreach(_dsk_sfizz_property IN ITEMS COMPILE_DEFINITIONS INTERFACE_COMPILE_DEFINITIONS)
            get_target_property(_dsk_sfizz_definitions ${_dsk_sfizz_target} ${_dsk_sfizz_property})
            if(_dsk_sfizz_definitions)
                list(REMOVE_ITEM _dsk_sfizz_definitions "SFIZZ_ENABLE_RELEASE_DBG=1")
                set_property(TARGET ${_dsk_sfizz_target}
                    PROPERTY ${_dsk_sfizz_property} "${_dsk_sfizz_definitions}")
            endif()
        endforeach()
    endforeach()
    unset(_dsk_sfizz_definitions)

    target_link_libraries(DuskStudio PRIVATE sfizz::static sfizz::pugixml)
    target_compile_definitions(DuskStudio PRIVATE DUSKSTUDIO_HAS_MULTISAMPLE=1)
    target_sources(DuskStudio PRIVATE
        src/engine/multisample/DuskMultisampleProcessor.cpp
        src/engine/multisample/MultisampleLoader.cpp
        src/engine/multisample/AriaBank.cpp
        src/engine/multisample/AriaGui.cpp
        src/engine/multisample/Sf2Reader.cpp
        src/engine/multisample/Sf2ToSfz.cpp
        src/ui/multisample/DuskMultisampleEditor.cpp
        src/ui/multisample/AriaGuiComponent.cpp)

    # SF2 (SoundFont 2) playback is native: Sf2Reader + Sf2ToSfz convert
    # the SoundFont to SFZ + extracted WAVs and run it through the
    # already-vendored sfizz engine. No fluidsynth dependency, so a
    # self-contained install plays SF2 with nothing extra to bundle.
endif()

target_compile_definitions(DuskStudio PRIVATE
    # Project version for JUCE-free code (the native CLAP host reports it to
    # every hosted plugin). Sourced from the VERSION file via project().
    DUSKSTUDIO_VERSION_STRING="${PROJECT_VERSION}"
    JUCE_WEB_BROWSER=0
    JUCE_USE_CURL=0
    $<$<BOOL:${DUSKSTUDIO_JUCE_HAS_FREE_ADD_FORMATS}>:DUSKSTUDIO_JUCE_HAS_FREE_ADD_FORMATS=1>
    $<$<BOOL:${DUSKSTUDIO_JUCE_HAS_WAYLAND}>:DUSKSTUDIO_JUCE_HAS_WAYLAND=1>
    JUCE_APPLICATION_NAME_STRING="Dusk Studio"
    JUCE_APPLICATION_VERSION_STRING="$<TARGET_PROPERTY:DuskStudio,JUCE_VERSION>"
    # Native Wayland windowing on Linux (plugdata fork). Bypasses XWayland
    # and the meta_window_unmanage assertion that crashes mutter when an
    # X11 toplevel is destroyed while focused.
    $<$<PLATFORM_ID:Linux>:JUCE_WAYLAND=1>
    # Plugin host formats. Default JUCE setting is OFF; turn on the two
    # formats we actually scan + load (VST3 and LV2 - both popular on Linux
    # via yabridge / native ports). Without these, addDefaultFormats()
    # registers nothing and every plugin load fails with "No compatible
    # plug-in format exists for this plug-in".
    JUCE_PLUGINHOST_VST3=1
    JUCE_PLUGINHOST_LV2=1
    # AU is the dominant native plugin format on macOS; without this
    # define the format is silently absent from addDefaultFormats().
    JUCE_PLUGINHOST_AU=$<IF:$<PLATFORM_ID:Darwin>,1,0>)

if((CMAKE_SYSTEM_NAME STREQUAL "Linux") AND TARGET juce::pkgconfig_JUCE_WAYLAND_LINUX_DEPS)
    # Pulls in wayland-client / xkbcommon / libdecor-0 include paths.
    # Linkage is dlopen at runtime (NOLINK in the JUCE pkg-config target),
    # so this is purely for the headers exposed via juce_gui_basics.h
    # under JUCE_WAYLAND.
    target_link_libraries(DuskStudio PRIVATE juce::pkgconfig_JUCE_WAYLAND_LINUX_DEPS)
endif()

# Linux uses the native device layer, so JUCE's device module links only on
# macOS and Windows, for DeviceManagerJuce.cpp and the JUCE MIDI fallback.
if(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_link_libraries(DuskStudio PRIVATE juce::juce_audio_devices)
endif()

target_link_libraries(DuskStudio PRIVATE
    juce::juce_audio_basics
    juce::juce_audio_formats
    juce::juce_audio_processors
    juce::juce_core
    juce::juce_data_structures
    juce::juce_events
    juce::juce_graphics
    juce::juce_gui_basics
    juce::juce_gui_extra
    juce::juce_recommended_config_flags
    juce::juce_recommended_warning_flags)

if(WIN32)
    # Wide special-folder resolution in foundation/Fs.h plus the per-user ACL
    # and token checks used by the single-instance named pipe; bcrypt:
    # BCryptGenRandom for the unguessable IPC pipe name.
    target_link_libraries(DuskStudio PRIVATE shell32 ole32 advapi32 bcrypt)
endif()

if(DUSKSTUDIO_WITH_ACCESSKIT)
    target_link_libraries(DuskStudio PRIVATE dusk_accesskit)
endif()

# Several simultaneous editor scenario compiles can exhaust the macOS runner's 7 GB.
if(DUSKSTUDIO_LIMIT_SCENARIO_COMPILES AND CMAKE_GENERATOR MATCHES "Ninja" AND CMAKE_VERSION VERSION_GREATER_EQUAL 4.2)
    set_property(GLOBAL APPEND PROPERTY JOB_POOLS dusk_scenarios=2)
    get_target_property(_scenario_sources DuskStudio SOURCES)
    list(FILTER _scenario_sources INCLUDE REGEX "src/ui/scenario/cases/.*[.]cpp$")
    set_property(SOURCE ${_scenario_sources} PROPERTY JOB_POOL_COMPILE dusk_scenarios)
endif()

# LTO is on by default for release builds (5-10% smaller binary, slight perf
# win) but it serializes the GCC link stage — lto-wrapper runs LTRANS jobs
# one at a time, idling 127 of your 128 cores for 2-4 minutes per build.
# For local dev iterations that's painful, so make it opt-in: pass
# -DDUSKSTUDIO_ENABLE_LTO=ON when you want it (CI / release packaging).
if(DUSKSTUDIO_ENABLE_LTO)
    target_link_libraries(DuskStudio PRIVATE juce::juce_recommended_lto_flags)
else()
    set_property(TARGET DuskStudio PROPERTY INTERPROCEDURAL_OPTIMIZATION FALSE)
endif()

# Treat warnings as errors on the Dusk Studio target. Off by default; opt-in
# via -DDUSKSTUDIO_STRICT_WARNINGS=ON. Vendored DSP HEADERS are marked SYSTEM
# above and suppressed; a .cpp compiled from the plugins repo is not.
option(DUSKSTUDIO_STRICT_WARNINGS "Treat warnings as errors on the Dusk Studio target" OFF)
if(DUSKSTUDIO_STRICT_WARNINGS)
    if(MSVC)
        target_compile_options(DuskStudio PRIVATE /WX)
    else()
        target_compile_options(DuskStudio PRIVATE -Werror)
    endif()
endif()

if(DUSKSTUDIO_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()

# Packaging via CPack. Generators are selected by scripts/package-*.{sh,ps1}
# at cpack invocation time (-G DEB / -G RPM / -G WIX / -G DragNDrop);
# this block just supplies the metadata each generator reads. The Linux
# tarball is not CPack: scripts/package-tarball.sh stages artefacts directly.
install(TARGETS DuskStudio
        RUNTIME DESTINATION bin
        BUNDLE  DESTINATION .)
if(WIN32 AND DUSKSTUDIO_ENABLE_NATIVE_UI
   AND DUSKSTUDIO_WINDOWS_SOFTWARE_OPENGL_DIR)
    install(FILES
                "${DUSKSTUDIO_WINDOWS_SOFTWARE_OPENGL_DIR}/opengl32.dll"
                "${DUSKSTUDIO_WINDOWS_SOFTWARE_OPENGL_DIR}/libgallium_wgl.dll"
            DESTINATION bin)
endif()
# No package carries the manual or the screenshots QUICKSTART.md links by
# relative path, so every package installs a copy whose links point at the
# tagged source instead. package-tarball.sh runs the same script.
set(DUSKSTUDIO_SHIPPED_QUICKSTART "${CMAKE_CURRENT_BINARY_DIR}/packaging/QUICKSTART.md")
execute_process(
    COMMAND "${CMAKE_COMMAND}"
            "-DQUICKSTART_IN=${CMAKE_CURRENT_SOURCE_DIR}/QUICKSTART.md"
            "-DQUICKSTART_OUT=${DUSKSTUDIO_SHIPPED_QUICKSTART}"
            "-DQUICKSTART_VERSION=${PROJECT_VERSION}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/scripts/ship-quickstart.cmake"
    RESULT_VARIABLE duskstudio_quickstart_rc)
if(NOT duskstudio_quickstart_rc EQUAL 0)
    message(FATAL_ERROR "scripts/ship-quickstart.cmake failed (${duskstudio_quickstart_rc})")
endif()
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
             QUICKSTART.md scripts/ship-quickstart.cmake)
if(APPLE)
    # Keep a copy inside the installed bundle so Settings > Quickstart still
    # works after the user drags only DuskStudio.app into /Applications. Install
    # it before finalize-macos-bundle.sh signs the staged bundle.
    install(FILES "${DUSKSTUDIO_SHIPPED_QUICKSTART}"
            DESTINATION "DuskStudio.app/Contents/Resources")
    # Installing a bundle rewrites its Mach-O load commands, so the POST_BUILD
    # signature above is invalid by the time CPack stages the .app, and the
    # staged copy is still missing the dylibs it links from the private prefix
    # that scripts/build-macos-runtime-deps.sh builds. Repair both on
    # the installed tree, where nothing runs after us. This signature is the
    # one that ships, so DUSKSTUDIO_CODESIGN_IDENTITY in the environment of
    # cpack overrides the configured identity: the release job only has its
    # Developer ID after configuring.
    install(CODE "
        execute_process(
            COMMAND \"${CMAKE_CURRENT_SOURCE_DIR}/scripts/finalize-macos-bundle.sh\"
                    \"\${CMAKE_INSTALL_PREFIX}/DuskStudio.app\"
                    \"${DUSKSTUDIO_CODESIGN_IDENTITY}\"
                    \"${CMAKE_CURRENT_BINARY_DIR}/DuskStudio_artefacts/JuceLibraryCode/DuskStudio.entitlements\"
            RESULT_VARIABLE duskstudio_finalize_rc)
        if(NOT duskstudio_finalize_rc EQUAL 0)
            message(FATAL_ERROR \"finalize-macos-bundle.sh failed (\${duskstudio_finalize_rc})\")
        endif()")
endif()
# On Linux/Windows the plugin host is a separate executable that the main app
# resolves beside itself.  Building it as a dependency is not enough: CPack
# only packages targets with install rules, so omitting this target left the
# Windows MSI without the sandbox scanner (issue #116).  The macOS helper is
# already inside DuskStudio.app/Contents/MacOS because its runtime output is
# directed beside the app executable, and installing the bundle carries it.
if(TARGET dusk-studio-plugin-host AND NOT APPLE)
    install(TARGETS dusk-studio-plugin-host
            RUNTIME DESTINATION bin)
endif()
# XDG desktop integration, which only the Linux packages have a consumer for:
# unguarded, these land at the root of the DMG and inside the MSI. The Linux
# tarball is not CPack and stages its own copies in scripts/package-tarball.sh.
if(UNIX AND NOT APPLE)
    install(FILES "${CMAKE_CURRENT_SOURCE_DIR}/packaging/audio.dusk.studio.desktop"
            DESTINATION share/applications)
    install(FILES "${CMAKE_CURRENT_SOURCE_DIR}/packaging/DuskStudio.appdata.xml"
            DESTINATION share/metainfo)
    install(FILES "${CMAKE_CURRENT_SOURCE_DIR}/packaging/DuskStudio.mime.xml"
            DESTINATION share/mime/packages)
endif()
# GPL section 4: the license text must accompany every binary distribution, so
# it ships as a file inside the package - CPACK_RESOURCE_FILE_LICENSE only
# feeds the installer's EULA page and leaves nothing on disk. Linux packages
# use the FHS location, and deb additionally wants share/doc/<pkg>/copyright.
# The DMG and the MSI take the texts at the install root instead: writing into
# DuskStudio.app would invalidate the ad-hoc signature scripts/package-macos.sh
# applies before cpack stages the bundle.
if(UNIX AND NOT APPLE)
    install(FILES "${CMAKE_CURRENT_SOURCE_DIR}/LICENSE"
                  "${CMAKE_CURRENT_SOURCE_DIR}/LICENSES.txt"
            DESTINATION share/doc/dusk-studio)
    install(FILES "${CMAKE_CURRENT_SOURCE_DIR}/packaging/copyright"
            DESTINATION share/doc/dusk-studio)
    # Reachable before the app is opened, which is the point: a user who cannot
    # get a device configured has not got as far as the in-app link. The Linux
    # tarball is not CPack and stages its own copy in package-tarball.sh.
    install(FILES "${DUSKSTUDIO_SHIPPED_QUICKSTART}"
            DESTINATION share/doc/dusk-studio)
else()
    install(FILES "${CMAKE_CURRENT_SOURCE_DIR}/LICENSE"
                  "${CMAKE_CURRENT_SOURCE_DIR}/LICENSES.txt"
            DESTINATION .)
    if(WIN32)
        # A stock Windows has no program for .md, and the shell answers with the
        # "how do you want to open this file" chooser rather than the quickstart.
        # Every Windows opens .txt.
        install(FILES "${DUSKSTUDIO_SHIPPED_QUICKSTART}"
                DESTINATION . RENAME QUICKSTART.txt)
    else()
        install(FILES "${DUSKSTUDIO_SHIPPED_QUICKSTART}" DESTINATION .)
    endif()
endif()
# The hicolor size the .desktop Icon=DuskStudio key resolves. Committed rather
# than derived at build time so cpack DEB/RPM cannot emit an iconless package;
# regenerate from the master asset with
# `magick assets/ds-icon.png -resize 256x256 -strip packaging/DuskStudio.png`
# (ImageMagick 6 spells the command `convert`).
# Nothing verifies the two stay in sync, so regenerating after editing
# assets/ds-icon.png is on whoever edits it.
if(UNIX AND NOT APPLE)
    install(FILES "${CMAKE_CURRENT_SOURCE_DIR}/packaging/DuskStudio.png"
            DESTINATION share/icons/hicolor/256x256/apps)
endif()

set(CPACK_PACKAGE_NAME              "dusk-studio")
set(CPACK_PACKAGE_VENDOR            "Dusk Audio")
set(CPACK_PACKAGE_VERSION           "${DUSKSTUDIO_VERSION}")
set(CPACK_PACKAGE_DESCRIPTION_SUMMARY "Portastudio-style 24-channel DAW")
set(CPACK_PACKAGE_HOMEPAGE_URL      "https://github.com/dusk-audio/dusk-studio")
set(CPACK_PACKAGE_CONTACT           "Dusk Audio <marc@duskaudio.com>")
set(CPACK_RESOURCE_FILE_LICENSE     "${CMAKE_CURRENT_SOURCE_DIR}/LICENSE")
set(CPACK_PACKAGE_INSTALL_DIRECTORY "Dusk Studio")

# Debian: runtime deps gathered automatically via dpkg-shlibdeps when
# the package is built on an Ubuntu/Debian host. Both audio backends are
# linked in, so the PipeWire client library is needed even on an ALSA-only
# machine. GTK is pulled in by juce_gui_basics.
set(CPACK_DEBIAN_PACKAGE_SHLIBDEPS  ON)
set(CPACK_DEBIAN_PACKAGE_DEPENDS    "libc6, libstdc++6, libasound2, libpipewire-0.3-0, libgtk-3-0, libxcb1, libxcb-cursor0")
set(CPACK_DEBIAN_PACKAGE_SECTION    "sound")
set(CPACK_DEBIAN_PACKAGE_PRIORITY   "optional")

# RPM: dependency auto-extraction from ELF symbols; explicit hints for
# the dynamic GTK/X11 stack that JUCE expects on Fedora/RHEL.
set(CPACK_RPM_PACKAGE_REQUIRES      "alsa-lib, gtk3, libxcb, xcb-util-cursor")
set(CPACK_RPM_PACKAGE_LICENSE       "GPL-3.0-or-later")
set(CPACK_RPM_PACKAGE_GROUP         "Applications/Multimedia")

# Windows WIX MSI. GUIDs are STABLE per product family; the upgrade
# GUID lets newer installers replace older ones in-place.
set(CPACK_WIX_UPGRADE_GUID          "8F2C9C3E-5F4B-4D9E-B7A1-3E7E8D9F0C12")
set(CPACK_WIX_PRODUCT_GUID          "*")  # generated per build per WIX best practice

# The WIX generator only accepts a .txt or .rtf license and derives the
# type from the extension; the repo's LICENSE is extensionless (fine for
# deb/rpm/dmg) so cpack -G WIX dies with "unsupported WiX License file
# extension ''". Stage a .txt copy and point the license at it on Windows
# only — cpack converts the .txt to RTF for the installer's EULA page.
if(WIN32)
    configure_file("${CMAKE_CURRENT_SOURCE_DIR}/LICENSE"
                   "${CMAKE_CURRENT_BINARY_DIR}/LICENSE.txt" COPYONLY)
    set(CPACK_RESOURCE_FILE_LICENSE "${CMAKE_CURRENT_BINARY_DIR}/LICENSE.txt")

    # Start Menu + desktop shortcuts. Without CPACK_PACKAGE_EXECUTABLES the
    # WIX generator installs the .exe to bin/ but creates no shortcut, so the
    # app only appears in the install folder. The pair is
    # "<exe-name-without-.exe>" "<shortcut label>"; CREATE_DESKTOP_LINKS adds
    # the desktop icon for the same executable.
    set(CPACK_PACKAGE_EXECUTABLES "DuskStudio" "Dusk Studio")
    set(CPACK_CREATE_DESKTOP_LINKS "DuskStudio")

    # The files go to Program Files, so the product, its shortcuts and its
    # uninstall entry belong to every account. Left unset, CPack writes no
    # install scope (policy CMP0172 is not NEW under our minimum version) and
    # Windows registers the product for the installing account only.
    set(CPACK_WIX_INSTALL_SCOPE "perMachine")
    # Stops the install while a per-user copy from 0.13 or earlier holds the
    # same folder; Windows Installer never upgrades across the two scopes.
    set(CPACK_WIX_PATCH_FILE "${CMAKE_CURRENT_SOURCE_DIR}/packaging/windows/wix-patch.xml")
endif()

# macOS DMG: cpack -G DragNDrop. scripts/package-macos.sh wraps it with
# an ad-hoc codesign (unsigned by design - no notarization).
set(CPACK_DMG_FORMAT                "UDZO")
set(CPACK_DMG_VOLUME_NAME           "Dusk Studio ${DUSKSTUDIO_VERSION}")

# Package filename platform suffix. CPack defaults to the kernel name
# ("Darwin") on macOS and "win64" on Windows - override both to a user-facing,
# OS-and-arch-explicit suffix so every platform shares one scheme:
# dusk-studio-<version>-<OS>-<arch>.<ext> (macOS-arm64 / Windows-x64 /
# Linux-x86_64). macOS is Apple-Silicon-only (won't run on Intel Macs).
if(APPLE)
    set(CPACK_SYSTEM_NAME "macOS-arm64")
elseif(WIN32)
    set(CPACK_SYSTEM_NAME "Windows-x64")
endif()

include(CPack)
