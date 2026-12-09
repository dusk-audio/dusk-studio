# AccessKit (https://accesskit.dev), the screen-reader bridge behind the
# console's accessibility tree: AT-SPI on Linux, NSAccessibility on macOS and
# UI Automation on Windows. Its C bindings, accesskit-c, are Rust; this module
# downloads the pinned source, builds it as a static library with the pinned
# Rust toolchain and exposes it as the imported target dusk_accesskit, which
# carries the header and DUSKSTUDIO_HAS_ACCESSKIT=1.
#
# Built from source rather than taken prebuilt: upstream's Linux binaries need
# GLIBC 2.39, newer than the Ubuntu 22.04 floor CI and the release build on.
#
# Cargo runs with a CARGO_HOME inside the build tree, so it neither reads nor
# writes the user's cargo state, and always --locked to upstream's Cargo.lock.
# Configure fetches the crates; the build runs offline.
#
# DUSKSTUDIO_WITH_ACCESSKIT defaults to whether cargo and rustc RUST_TOOLCHAIN
# or newer were found. An explicit ON without them fails the configure; CI and
# the release pass ON, so a runner without Rust cannot drop accessibility from a
# build without anyone noticing.

set(DUSKSTUDIO_ACCESSKIT_VERSION "0.23.2")
set(DUSKSTUDIO_ACCESSKIT_COMMIT "99023c87eca49531a8e1efc4657e35779257a463")
set(DUSKSTUDIO_ACCESSKIT_SHA256 "c1e48a7cef12bba675ef364590ddb1fda7b4319155f1e3633a1c626bef420836")
set(DUSKSTUDIO_ACCESSKIT_URL
    "https://github.com/AccessKit/accesskit-c/archive/${DUSKSTUDIO_ACCESSKIT_COMMIT}.tar.gz")

set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/RUST_TOOLCHAIN")
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/RUST_TOOLCHAIN" DUSKSTUDIO_RUST_TOOLCHAIN)
string(STRIP "${DUSKSTUDIO_RUST_TOOLCHAIN}" DUSKSTUDIO_RUST_TOOLCHAIN)
if(NOT DUSKSTUDIO_RUST_TOOLCHAIN MATCHES "^[0-9]+\\.[0-9]+\\.[0-9]+$")
    message(FATAL_ERROR
        "RUST_TOOLCHAIN must hold one Rust release such as 1.87.0, not "
        "'${DUSKSTUDIO_RUST_TOOLCHAIN}'")
endif()

set(DUSKSTUDIO_ACCESSKIT_RUST_TARGET "")
set(_dusk_ak_no_target
    "no Rust target is known for ${CMAKE_SYSTEM_NAME} ${CMAKE_SYSTEM_PROCESSOR} with ${CMAKE_CXX_COMPILER_ID}")
if(APPLE)
    set(_dusk_ak_arch "${CMAKE_OSX_ARCHITECTURES}")
    if(NOT _dusk_ak_arch)
        set(_dusk_ak_arch "${CMAKE_SYSTEM_PROCESSOR}")
    endif()
    if(_dusk_ak_arch MATCHES ";")
        set(_dusk_ak_no_target
            "AccessKit is built for one architecture, and CMAKE_OSX_ARCHITECTURES is '${_dusk_ak_arch}'")
    elseif(_dusk_ak_arch MATCHES "^(arm64|aarch64)$")
        set(DUSKSTUDIO_ACCESSKIT_RUST_TARGET "aarch64-apple-darwin")
    elseif(_dusk_ak_arch STREQUAL "x86_64")
        set(DUSKSTUDIO_ACCESSKIT_RUST_TARGET "x86_64-apple-darwin")
    endif()
elseif(WIN32)
    if(MSVC)
        set(_dusk_ak_arch "${MSVC_CXX_ARCHITECTURE_ID}")
        if(_dusk_ak_arch MATCHES "^(x64|X64|AMD64)$")
            set(DUSKSTUDIO_ACCESSKIT_RUST_TARGET "x86_64-pc-windows-msvc")
        elseif(_dusk_ak_arch MATCHES "^(ARM64|arm64)$")
            set(DUSKSTUDIO_ACCESSKIT_RUST_TARGET "aarch64-pc-windows-msvc")
        endif()
    endif()
elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64|amd64)$")
        set(DUSKSTUDIO_ACCESSKIT_RUST_TARGET "x86_64-unknown-linux-gnu")
    elseif(CMAKE_SYSTEM_PROCESSOR MATCHES "^(aarch64|arm64)$")
        set(DUSKSTUDIO_ACCESSKIT_RUST_TARGET "aarch64-unknown-linux-gnu")
    endif()
endif()

set(_dusk_ak_cargo_hints "")
if(DEFINED ENV{CARGO_HOME})
    list(APPEND _dusk_ak_cargo_hints "$ENV{CARGO_HOME}/bin")
endif()
if(CMAKE_HOST_WIN32)
    list(APPEND _dusk_ak_cargo_hints "$ENV{USERPROFILE}/.cargo/bin")
else()
    list(APPEND _dusk_ak_cargo_hints "$ENV{HOME}/.cargo/bin")
endif()
find_program(DUSKSTUDIO_CARGO cargo HINTS ${_dusk_ak_cargo_hints})
find_program(DUSKSTUDIO_RUSTC rustc HINTS ${_dusk_ak_cargo_hints})

# Prints "rustc 1.87.0 (17067e9ac 2025-05-09)". Through rustup's proxies,
# RUSTUP_TOOLCHAIN selects the pinned release, and RUSTUP_AUTO_INSTALL=0 keeps
# a probe from downloading one.
function(_dusk_ak_rust_version out_var)
    set(${out_var} "" PARENT_SCOPE)
    execute_process(
        COMMAND "${CMAKE_COMMAND}" -E env RUSTUP_AUTO_INSTALL=0 ${ARGN}
                "${DUSKSTUDIO_RUSTC}" --version
        OUTPUT_VARIABLE _out
        RESULT_VARIABLE _result
        ERROR_QUIET
        OUTPUT_STRIP_TRAILING_WHITESPACE)
    if(_result EQUAL 0 AND _out MATCHES "^rustc ([0-9]+\\.[0-9]+\\.[0-9]+)")
        execute_process(
            COMMAND "${CMAKE_COMMAND}" -E env RUSTUP_AUTO_INSTALL=0 ${ARGN}
                    "${DUSKSTUDIO_CARGO}" --version
            RESULT_VARIABLE _cargo_result
            OUTPUT_QUIET ERROR_QUIET)
        if(_cargo_result EQUAL 0)
            set(${out_var} "${CMAKE_MATCH_1}" PARENT_SCOPE)
        endif()
    endif()
endfunction()

set(_dusk_ak_problem "")
set(DUSKSTUDIO_ACCESSKIT_RUST_ENV "")
set(DUSKSTUDIO_ACCESSKIT_RUST_VERSION "")
if(NOT DUSKSTUDIO_ACCESSKIT_RUST_TARGET)
    set(_dusk_ak_problem "${_dusk_ak_no_target}")
elseif(NOT DUSKSTUDIO_CARGO OR NOT DUSKSTUDIO_RUSTC)
    set(_dusk_ak_problem "cargo and rustc were not found")
else()
    _dusk_ak_rust_version(_dusk_ak_version "RUSTUP_TOOLCHAIN=${DUSKSTUDIO_RUST_TOOLCHAIN}")
    if(_dusk_ak_version STREQUAL DUSKSTUDIO_RUST_TOOLCHAIN)
        set(DUSKSTUDIO_ACCESSKIT_RUST_ENV "RUSTUP_TOOLCHAIN=${DUSKSTUDIO_RUST_TOOLCHAIN}")
    else()
        _dusk_ak_rust_version(_dusk_ak_version)
    endif()
    if(NOT _dusk_ak_version)
        set(_dusk_ak_problem "${DUSKSTUDIO_RUSTC} --version or ${DUSKSTUDIO_CARGO} --version failed")
    elseif(_dusk_ak_version VERSION_LESS DUSKSTUDIO_RUST_TOOLCHAIN)
        set(_dusk_ak_problem "rustc ${_dusk_ak_version} is older than ${DUSKSTUDIO_RUST_TOOLCHAIN}")
    else()
        set(DUSKSTUDIO_ACCESSKIT_RUST_VERSION "${_dusk_ak_version}")
        execute_process(
            COMMAND "${CMAKE_COMMAND}" -E env RUSTUP_AUTO_INSTALL=0 ${DUSKSTUDIO_ACCESSKIT_RUST_ENV}
                    "${DUSKSTUDIO_RUSTC}" --print sysroot
            OUTPUT_VARIABLE _dusk_ak_sysroot
            OUTPUT_STRIP_TRAILING_WHITESPACE
            ERROR_QUIET)
        file(TO_CMAKE_PATH "${_dusk_ak_sysroot}" _dusk_ak_sysroot)
        file(GLOB _dusk_ak_core
            "${_dusk_ak_sysroot}/lib/rustlib/${DUSKSTUDIO_ACCESSKIT_RUST_TARGET}/lib/libcore-*.rlib")
        if(NOT _dusk_ak_core)
            set(_dusk_ak_problem
                "rustc ${_dusk_ak_version} has no standard library for ${DUSKSTUDIO_ACCESSKIT_RUST_TARGET}")
        endif()
    endif()
endif()

set(_dusk_ak_found ON)
if(_dusk_ak_problem)
    set(_dusk_ak_found OFF)
endif()
option(DUSKSTUDIO_WITH_ACCESSKIT
       "Build the AccessKit accessibility bridge (needs cargo and rustc ${DUSKSTUDIO_RUST_TOOLCHAIN} or newer)"
       ${_dusk_ak_found})
if(NOT DUSKSTUDIO_WITH_ACCESSKIT)
    if(_dusk_ak_problem)
        message(STATUS "AccessKit: disabled, ${_dusk_ak_problem}")
    else()
        message(STATUS "AccessKit: disabled")
    endif()
    return()
endif()
if(_dusk_ak_problem AND NOT DUSKSTUDIO_ACCESSKIT_RUST_TARGET)
    message(FATAL_ERROR
        "AccessKit was requested (DUSKSTUDIO_WITH_ACCESSKIT=ON), but ${_dusk_ak_problem}. "
        "Pass -DDUSKSTUDIO_WITH_ACCESSKIT=OFF to build without it.")
elseif(_dusk_ak_problem)
    message(FATAL_ERROR
        "AccessKit was requested (DUSKSTUDIO_WITH_ACCESSKIT=ON), but ${_dusk_ak_problem}. "
        "Install Rust with rustup (https://rustup.rs), then run "
        "`rustup toolchain install ${DUSKSTUDIO_RUST_TOOLCHAIN} --profile minimal` and "
        "`rustup target add ${DUSKSTUDIO_ACCESSKIT_RUST_TARGET} --toolchain ${DUSKSTUDIO_RUST_TOOLCHAIN}`, "
        "or pass -DDUSKSTUDIO_WITH_ACCESSKIT=OFF.")
endif()

# A job that builds the app and the tests in two trees points both at one
# folder, so the library is compiled once.
set(DUSKSTUDIO_ACCESSKIT_DIR "${CMAKE_BINARY_DIR}/_deps/accesskit-c" CACHE PATH
    "Where AccessKit's source, crates and cargo output go")
set(_dusk_ak_default_jobs 4)
if(DEFINED ENV{CARGO_BUILD_JOBS} AND "$ENV{CARGO_BUILD_JOBS}" MATCHES "^[1-9][0-9]*$")
    set(_dusk_ak_default_jobs "$ENV{CARGO_BUILD_JOBS}")
endif()
# Cargo otherwise runs one rustc per host CPU beside the C++ build's own jobs.
set(DUSKSTUDIO_ACCESSKIT_JOBS "${_dusk_ak_default_jobs}" CACHE STRING
    "How many rustc processes the AccessKit build runs at once")
if(NOT DUSKSTUDIO_ACCESSKIT_JOBS MATCHES "^[1-9][0-9]*$")
    message(FATAL_ERROR "DUSKSTUDIO_ACCESSKIT_JOBS must be a positive number, not '${DUSKSTUDIO_ACCESSKIT_JOBS}'")
endif()
set(_dusk_ak_dir "${DUSKSTUDIO_ACCESSKIT_DIR}")
set(_dusk_ak_archive "${_dusk_ak_dir}/accesskit-c-${DUSKSTUDIO_ACCESSKIT_COMMIT}.tar.gz")
set(_dusk_ak_src "${_dusk_ak_dir}/src")
set(_dusk_ak_source_stamp "${_dusk_ak_dir}/source-commit")
set(_dusk_ak_cargo_home "${_dusk_ak_dir}/cargo-home")
set(_dusk_ak_target_dir "${_dusk_ak_dir}/target")

set(_dusk_ak_extracted "")
if(EXISTS "${_dusk_ak_source_stamp}" AND EXISTS "${_dusk_ak_src}/Cargo.lock")
    file(READ "${_dusk_ak_source_stamp}" _dusk_ak_extracted)
endif()
if(NOT _dusk_ak_extracted STREQUAL DUSKSTUDIO_ACCESSKIT_COMMIT)
    set(_dusk_ak_archive_hash "")
    if(EXISTS "${_dusk_ak_archive}")
        file(SHA256 "${_dusk_ak_archive}" _dusk_ak_archive_hash)
    endif()
    if(NOT _dusk_ak_archive_hash STREQUAL DUSKSTUDIO_ACCESSKIT_SHA256)
        message(STATUS "Fetching AccessKit C ${DUSKSTUDIO_ACCESSKIT_VERSION}")
        file(DOWNLOAD "${DUSKSTUDIO_ACCESSKIT_URL}" "${_dusk_ak_archive}"
            EXPECTED_HASH SHA256=${DUSKSTUDIO_ACCESSKIT_SHA256}
            TLS_VERIFY ON
            STATUS _dusk_ak_download)
        list(GET _dusk_ak_download 0 _dusk_ak_download_code)
        if(NOT _dusk_ak_download_code EQUAL 0)
            file(REMOVE "${_dusk_ak_archive}")
            message(FATAL_ERROR
                "Could not download ${DUSKSTUDIO_ACCESSKIT_URL}: ${_dusk_ak_download}. "
                "Reconfigure with network access to github.com, or pass "
                "-DDUSKSTUDIO_WITH_ACCESSKIT=OFF.")
        endif()
    endif()
    # Extracted whole on every change of pin, never patched in place, so the
    # source tree always matches the hashed archive.
    file(REMOVE_RECURSE "${_dusk_ak_src}" "${_dusk_ak_dir}/extract")
    file(ARCHIVE_EXTRACT INPUT "${_dusk_ak_archive}" DESTINATION "${_dusk_ak_dir}/extract")
    file(RENAME "${_dusk_ak_dir}/extract/accesskit-c-${DUSKSTUDIO_ACCESSKIT_COMMIT}" "${_dusk_ak_src}")
    file(REMOVE_RECURSE "${_dusk_ak_dir}/extract")
    file(WRITE "${_dusk_ak_source_stamp}" "${DUSKSTUDIO_ACCESSKIT_COMMIT}")
endif()

# Dusk's changes to five of the crates AccessKit locks. For AT-SPI: the Value
# interface's Text, a value event when only that text changes, and controls a
# clipping parent scrolled out of view that stay in the tree without Showing.
# For UI Automation and NSAccessibility: the same controls stay in the tree,
# UI Automation reads them, and anything with empty bounds, as offscreen, and
# neither hit test finds what cannot be seen.
# Each crate is downloaded at the version and checksum upstream's Cargo.lock
# names, and the build uses a workspace beside the pristine source that points
# [patch.crates-io] at patched copies, with the lock file checked in here, so
# --locked holds. The workspace is made again from the pristine archives on
# every configure, and every file in it is touched: a copy keeps the archive's
# old timestamps, and cargo would then keep a build of the previous patch.
set(_dusk_ak_patched_crates
    "accesskit_consumer|0.39.2|f3da8f27636015191b2264ee1df681503170a632cafd832fdc1edfdd4e3a2fd3|accesskit-consumer.patch"
    "accesskit_atspi_common|0.21.1|24f5baf62e34a4a6c30e3d697e4782f821a7337049c44c3b40576a27dfbb580d|accesskit-atspi-common.patch"
    "accesskit_unix|0.24.1|30d5192871228c54f1b0fb4a85cef000e11a3804f25d2165f14afa0daa67f3f6|accesskit-unix.patch"
    "accesskit_windows|0.35.2|498668b90da9995302a0055aaecad4756932333da2ddef6baee1c00844c430fc|accesskit-windows.patch"
    "accesskit_macos|0.27.2|123828ceeec755b05255e3976cb0852993202de98a0626c97dd8d34246991f84|accesskit-macos.patch")
set(_dusk_ak_patched_lock "${CMAKE_CURRENT_LIST_DIR}/accesskit-Cargo.lock")
set(_dusk_ak_ws "${_dusk_ak_dir}/patched")
find_package(Git QUIET)
if(NOT GIT_EXECUTABLE)
    message(FATAL_ERROR "AccessKit's patches are applied with git, which was not found.")
endif()
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_dusk_ak_patched_lock}")
file(REMOVE_RECURSE "${_dusk_ak_ws}")
file(MAKE_DIRECTORY "${_dusk_ak_ws}/accesskit-c")
file(COPY "${_dusk_ak_src}/Cargo.toml" "${_dusk_ak_src}/src" DESTINATION "${_dusk_ak_ws}/accesskit-c")
configure_file("${_dusk_ak_patched_lock}" "${_dusk_ak_ws}/accesskit-c/Cargo.lock" COPYONLY)
set(_dusk_ak_patch_section "\n[patch.crates-io]\n")
set(_dusk_ak_patch_hashes "")
foreach(_dusk_ak_crate IN LISTS _dusk_ak_patched_crates)
    string(REPLACE "|" ";" _dusk_ak_crate "${_dusk_ak_crate}")
    list(GET _dusk_ak_crate 0 _dusk_ak_name)
    list(GET _dusk_ak_crate 1 _dusk_ak_ver)
    list(GET _dusk_ak_crate 2 _dusk_ak_sum)
    list(GET _dusk_ak_crate 3 _dusk_ak_patch)
    set(_dusk_ak_patch "${CMAKE_CURRENT_LIST_DIR}/${_dusk_ak_patch}")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_dusk_ak_patch}")
    set(_dusk_ak_crate_file "${_dusk_ak_dir}/crates/${_dusk_ak_name}-${_dusk_ak_ver}.crate")
    set(_dusk_ak_crate_hash "")
    if(EXISTS "${_dusk_ak_crate_file}")
        file(SHA256 "${_dusk_ak_crate_file}" _dusk_ak_crate_hash)
    endif()
    if(NOT _dusk_ak_crate_hash STREQUAL _dusk_ak_sum)
        file(DOWNLOAD
            "https://static.crates.io/crates/${_dusk_ak_name}/${_dusk_ak_name}-${_dusk_ak_ver}.crate"
            "${_dusk_ak_crate_file}"
            EXPECTED_HASH SHA256=${_dusk_ak_sum}
            TLS_VERIFY ON
            STATUS _dusk_ak_download)
        list(GET _dusk_ak_download 0 _dusk_ak_download_code)
        if(NOT _dusk_ak_download_code EQUAL 0)
            file(REMOVE "${_dusk_ak_crate_file}")
            message(FATAL_ERROR
                "Could not download ${_dusk_ak_name} ${_dusk_ak_ver}: ${_dusk_ak_download}. "
                "Reconfigure with network access to static.crates.io, or pass "
                "-DDUSKSTUDIO_WITH_ACCESSKIT=OFF.")
        endif()
    endif()
    file(ARCHIVE_EXTRACT INPUT "${_dusk_ak_crate_file}" DESTINATION "${_dusk_ak_ws}/extract")
    file(RENAME "${_dusk_ak_ws}/extract/${_dusk_ak_name}-${_dusk_ak_ver}" "${_dusk_ak_ws}/${_dusk_ak_name}")
    # A repository of its own, so git applies the patch inside the copy and
    # not relative to a checkout the build folder happens to sit in.
    execute_process(
        COMMAND "${GIT_EXECUTABLE}" init -q
        WORKING_DIRECTORY "${_dusk_ak_ws}/${_dusk_ak_name}"
        OUTPUT_QUIET)
    execute_process(
        COMMAND "${GIT_EXECUTABLE}" apply --whitespace=nowarn "${_dusk_ak_patch}"
        WORKING_DIRECTORY "${_dusk_ak_ws}/${_dusk_ak_name}"
        RESULT_VARIABLE _dusk_ak_apply
        ERROR_VARIABLE _dusk_ak_apply_error)
    if(NOT _dusk_ak_apply EQUAL 0)
        message(FATAL_ERROR "Could not apply ${_dusk_ak_patch} to ${_dusk_ak_name} ${_dusk_ak_ver}:\n${_dusk_ak_apply_error}")
    endif()
    file(REMOVE_RECURSE "${_dusk_ak_ws}/${_dusk_ak_name}/.git")
    string(APPEND _dusk_ak_patch_section "${_dusk_ak_name} = { path = \"../${_dusk_ak_name}\" }\n")
    file(SHA256 "${_dusk_ak_patch}" _dusk_ak_hash)
    string(APPEND _dusk_ak_patch_hashes "${_dusk_ak_hash}\n")
endforeach()
file(REMOVE_RECURSE "${_dusk_ak_ws}/extract")
file(APPEND "${_dusk_ak_ws}/accesskit-c/Cargo.toml" "${_dusk_ak_patch_section}")
file(GLOB_RECURSE _dusk_ak_ws_files "${_dusk_ak_ws}/*")
file(TOUCH ${_dusk_ak_ws_files})
file(SHA256 "${_dusk_ak_patched_lock}" _dusk_ak_hash)
string(APPEND _dusk_ak_patch_hashes "${_dusk_ak_hash}\n")

# Every variable that reaches the build is named here. RUSTC keeps cargo on the
# rustc probed above, not one found on PATH. RUSTFLAGS overrides any rustflags
# from cargo configuration, and the encoded form, which would override
# RUSTFLAGS, is removed.
set(_dusk_ak_rustflags "")
set(_dusk_ak_target_env "")
if(MSVC)
    # The app links the static C runtime (/MT, CMAKE_MSVC_RUNTIME_LIBRARY above);
    # Rust's MSVC targets default to the DLL runtime.
    set(_dusk_ak_rustflags "-Ctarget-feature=+crt-static")
    # Under a developer environment (VCINSTALLDIR set) rustc runs whichever
    # link.exe is first on PATH, and in Git's bash that is coreutils' link, not
    # MSVC's. Cargo applies this to build scripts too when host and target match.
    if(CMAKE_LINKER)
        string(TOUPPER "${DUSKSTUDIO_ACCESSKIT_RUST_TARGET}" _dusk_ak_triple)
        string(REPLACE "-" "_" _dusk_ak_triple "${_dusk_ak_triple}")
        set(_dusk_ak_target_env "CARGO_TARGET_${_dusk_ak_triple}_LINKER=${CMAKE_LINKER}")
    endif()
elseif(APPLE AND CMAKE_OSX_DEPLOYMENT_TARGET)
    set(_dusk_ak_target_env "MACOSX_DEPLOYMENT_TARGET=${CMAKE_OSX_DEPLOYMENT_TARGET}")
endif()
set(_dusk_ak_env
    "${CMAKE_COMMAND}" -E env
    --unset=CARGO_ENCODED_RUSTFLAGS
    --unset=CARGO_BUILD_TARGET
    "CARGO_HOME=${_dusk_ak_cargo_home}"
    "RUSTC=${DUSKSTUDIO_RUSTC}"
    RUSTUP_AUTO_INSTALL=0
    ${DUSKSTUDIO_ACCESSKIT_RUST_ENV})
set(_dusk_ak_manifest "${_dusk_ak_ws}/accesskit-c/Cargo.toml")

execute_process(
    COMMAND ${_dusk_ak_env} "${DUSKSTUDIO_CARGO}" fetch --locked --offline --quiet
            --manifest-path "${_dusk_ak_manifest}" --target "${DUSKSTUDIO_ACCESSKIT_RUST_TARGET}"
    WORKING_DIRECTORY "${_dusk_ak_dir}"
    RESULT_VARIABLE _dusk_ak_fetch
    OUTPUT_QUIET ERROR_QUIET)
if(NOT _dusk_ak_fetch EQUAL 0)
    message(STATUS "Fetching the crates AccessKit C ${DUSKSTUDIO_ACCESSKIT_VERSION} locks")
    execute_process(
        COMMAND ${_dusk_ak_env} "${DUSKSTUDIO_CARGO}" fetch --locked --quiet
                --manifest-path "${_dusk_ak_manifest}" --target "${DUSKSTUDIO_ACCESSKIT_RUST_TARGET}"
        WORKING_DIRECTORY "${_dusk_ak_dir}"
        RESULT_VARIABLE _dusk_ak_fetch
        ERROR_VARIABLE _dusk_ak_fetch_error)
    if(NOT _dusk_ak_fetch EQUAL 0)
        message(FATAL_ERROR
            "cargo fetch for AccessKit failed:\n${_dusk_ak_fetch_error}\n"
            "Reconfigure with network access to crates.io, or pass "
            "-DDUSKSTUDIO_WITH_ACCESSKIT=OFF.")
    endif()
endif()

if(MSVC)
    set(_dusk_ak_lib "${_dusk_ak_target_dir}/${DUSKSTUDIO_ACCESSKIT_RUST_TARGET}/release/accesskit.lib")
else()
    set(_dusk_ak_lib "${_dusk_ak_target_dir}/${DUSKSTUDIO_ACCESSKIT_RUST_TARGET}/release/libaccesskit.a")
endif()

# Rewritten only when something that shapes the library changes, so a
# reconfigure alone does not rebuild it.
set(_dusk_ak_build_stamp "${_dusk_ak_dir}/build-inputs")
set(_dusk_ak_build_inputs
    "${DUSKSTUDIO_ACCESSKIT_COMMIT}\n${DUSKSTUDIO_ACCESSKIT_RUST_VERSION}\n${DUSKSTUDIO_RUSTC}\n"
    "${DUSKSTUDIO_ACCESSKIT_RUST_TARGET}\n${_dusk_ak_rustflags}\n${_dusk_ak_target_env}\n"
    "${_dusk_ak_patch_hashes}")
string(CONCAT _dusk_ak_build_inputs ${_dusk_ak_build_inputs})
set(_dusk_ak_old_inputs "")
if(EXISTS "${_dusk_ak_build_stamp}")
    file(READ "${_dusk_ak_build_stamp}" _dusk_ak_old_inputs)
endif()
if(NOT _dusk_ak_old_inputs STREQUAL _dusk_ak_build_inputs)
    file(WRITE "${_dusk_ak_build_stamp}" "${_dusk_ak_build_inputs}")
endif()

# Only the staticlib: upstream's manifest also asks for a cdylib nothing here
# uses. Upstream's release profile is kept apart from its debug info, which the
# C++ side of a release build does not carry either. The touch keeps the
# library newer than its inputs when cargo finds nothing to do.
add_custom_command(
    OUTPUT "${_dusk_ak_lib}"
    COMMAND ${_dusk_ak_env}
            "RUSTFLAGS=${_dusk_ak_rustflags}"
            "CARGO_BUILD_JOBS=${DUSKSTUDIO_ACCESSKIT_JOBS}"
            CARGO_PROFILE_RELEASE_DEBUG=false
            ${_dusk_ak_target_env}
            "${DUSKSTUDIO_CARGO}" rustc --locked --offline --release --lib
            --crate-type staticlib
            --manifest-path "${_dusk_ak_manifest}"
            --target "${DUSKSTUDIO_ACCESSKIT_RUST_TARGET}"
            --target-dir "${_dusk_ak_target_dir}"
    COMMAND "${CMAKE_COMMAND}" -E touch_nocreate "${_dusk_ak_lib}"
    DEPENDS "${_dusk_ak_build_stamp}"
    WORKING_DIRECTORY "${_dusk_ak_dir}"
    COMMENT "Building AccessKit C ${DUSKSTUDIO_ACCESSKIT_VERSION} with Rust ${DUSKSTUDIO_ACCESSKIT_RUST_VERSION}"
    VERBATIM)
add_custom_target(dusk_accesskit_build DEPENDS "${_dusk_ak_lib}")

# The patched crates' own tests, run from the suite on Linux, where the patches
# change what the adapter reports. Debug builds of those crates, in a target
# folder of their own.
set(DUSKSTUDIO_ACCESSKIT_CRATE_TESTS
    ${_dusk_ak_env}
    "CARGO_BUILD_JOBS=${DUSKSTUDIO_ACCESSKIT_JOBS}"
    "${DUSKSTUDIO_CARGO}" test --locked --offline --quiet
    -p accesskit_consumer -p accesskit_atspi_common
    --manifest-path "${_dusk_ak_manifest}"
    --target-dir "${_dusk_ak_dir}/test-target")

add_library(dusk_accesskit STATIC IMPORTED GLOBAL)
set_target_properties(dusk_accesskit PROPERTIES
    IMPORTED_LOCATION "${_dusk_ak_lib}"
    INTERFACE_INCLUDE_DIRECTORIES "${_dusk_ak_src}/include"
    INTERFACE_COMPILE_DEFINITIONS "DUSKSTUDIO_HAS_ACCESSKIT=1")
add_dependencies(dusk_accesskit dusk_accesskit_build)

# The system libraries `rustc --print native-static-libs` reports for each
# target, less the C and C++ runtimes the C++ linker adds itself; Windows also
# keeps the ones upstream's accesskit-config.cmake names. Upstream's Linux
# -static-libgcc is left out: it would put a second unwinder beside the
# libgcc_s the C++ runtime already loads.
if(APPLE)
    target_link_libraries(dusk_accesskit INTERFACE
        "-framework AppKit" "-framework Foundation" objc)
elseif(WIN32)
    target_link_libraries(dusk_accesskit INTERFACE
        advapi32 bcrypt dbghelp kernel32 ntdll ole32 oleaut32 propsys
        runtimeobject uiautomationcore user32 userenv ws2_32)
    # The library asks for the release static runtime, libcmt; a Debug build
    # links its debug twin, libcmtd, which provides the same symbols.
    set_property(TARGET dusk_accesskit APPEND PROPERTY INTERFACE_LINK_OPTIONS
        "$<$<CONFIG:Debug>:/NODEFAULTLIB:libcmt.lib>")
else()
    target_link_libraries(dusk_accesskit INTERFACE gcc_s util rt pthread m dl)
endif()

message(STATUS
    "AccessKit: C ${DUSKSTUDIO_ACCESSKIT_VERSION} for ${DUSKSTUDIO_ACCESSKIT_RUST_TARGET}, "
    "Rust ${DUSKSTUDIO_ACCESSKIT_RUST_VERSION} (${DUSKSTUDIO_RUSTC})")
