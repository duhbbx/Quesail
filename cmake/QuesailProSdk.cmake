# Configures closed-source Quesail Pro shared libraries (`doc_export`, `sql_engine`, `migration_pro`).
# - AUTO (default): uses local `pro/` (or sibling `../quesail-pro`) if present, otherwise PREBUILT.
# - LOCAL: builds directly from `QUESAIL_PRO_SRC_DIR` (defaults to `${CMAKE_CURRENT_SOURCE_DIR}/pro`).
# - PREBUILT: downloads/extracts verified prebuilt SDK archive from `cmake/pro_sdk_manifest.json` or `QUESAIL_PRO_ARCHIVE`.
# - OFF: disables closed-source dynamic libraries (pure open-source build with basic lexical fallbacks).

set(QUESAIL_PRO_MODE "AUTO" CACHE STRING "Quesail Pro SDK mode: AUTO, LOCAL, PREBUILT, or OFF")
set(QUESAIL_PRO_SRC_DIR "" CACHE PATH "Path to private pro/ directory when building from source")
set(QUESAIL_PRO_ARCHIVE "" CACHE FILEPATH "Optional local tar.gz/zip prebuilt SDK archive for airgapped builds")
option(QUESAIL_PRO_STRICT_HOST_SIGNATURE "Enforce Apple/host code signature checks inside Pro libraries" OFF)

set(_quesail_resolved_pro_mode "${QUESAIL_PRO_MODE}")
if(_quesail_resolved_pro_mode STREQUAL "AUTO")
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/pro/CMakeLists.txt")
        set(_quesail_resolved_pro_mode "LOCAL")
        set(_quesail_pro_dir "${CMAKE_CURRENT_SOURCE_DIR}/pro")
    elseif(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../quesail-pro/CMakeLists.txt")
        set(_quesail_resolved_pro_mode "LOCAL")
        set(_quesail_pro_dir "${CMAKE_CURRENT_SOURCE_DIR}/../quesail-pro")
    else()
        set(_quesail_resolved_pro_mode "PREBUILT")
    endif()
elseif(_quesail_resolved_pro_mode STREQUAL "LOCAL")
    if(QUESAIL_PRO_SRC_DIR)
        set(_quesail_pro_dir "${QUESAIL_PRO_SRC_DIR}")
    elseif(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/pro/CMakeLists.txt")
        set(_quesail_pro_dir "${CMAKE_CURRENT_SOURCE_DIR}/pro")
    elseif(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../quesail-pro/CMakeLists.txt")
        set(_quesail_pro_dir "${CMAKE_CURRENT_SOURCE_DIR}/../quesail-pro")
    else()
        message(FATAL_ERROR "QUESAIL_PRO_MODE=LOCAL selected, but no pro/CMakeLists.txt was found.")
    endif()
endif()

set(QUESAIL_PRO_ACTIVE_MODE "${_quesail_resolved_pro_mode}" CACHE STRING "Resolved Quesail Pro mode" FORCE)
set(QUESAIL_PRO_OUTPUT_DIR "${CMAKE_BINARY_DIR}/pro_libs")
file(MAKE_DIRECTORY "${QUESAIL_PRO_OUTPUT_DIR}")

if(WIN32)
    set(QUESAIL_PRO_LIB_FILES
        "${QUESAIL_PRO_OUTPUT_DIR}/quesail_doc_export.dll"
        "${QUESAIL_PRO_OUTPUT_DIR}/quesail_sql_engine.dll"
        "${QUESAIL_PRO_OUTPUT_DIR}/quesail_migration_pro.dll"
    )
elseif(APPLE)
    set(QUESAIL_PRO_LIB_FILES
        "${QUESAIL_PRO_OUTPUT_DIR}/libquesail_doc_export.dylib"
        "${QUESAIL_PRO_OUTPUT_DIR}/libquesail_sql_engine.dylib"
        "${QUESAIL_PRO_OUTPUT_DIR}/libquesail_migration_pro.dylib"
    )
else()
    set(QUESAIL_PRO_LIB_FILES
        "${QUESAIL_PRO_OUTPUT_DIR}/libquesail_doc_export.so"
        "${QUESAIL_PRO_OUTPUT_DIR}/libquesail_sql_engine.so"
        "${QUESAIL_PRO_OUTPUT_DIR}/libquesail_migration_pro.so"
    )
endif()

if(_quesail_resolved_pro_mode STREQUAL "LOCAL")
    set(QUESAIL_ROOT_DIR "${CMAKE_CURRENT_SOURCE_DIR}")
    set(QUESAIL_PRO_ALLOW_TEST_KEY OFF)
    if(BUILD_TESTING AND QUESAIL_BUILD_TESTS)
        set(QUESAIL_PRO_ALLOW_TEST_KEY ON)
    endif()
    set(QUESAIL_PRO_HAS_OPENSSL OFF)
    if(NOT QUESAIL_WIN7)
        find_package(OpenSSL QUIET)
        if(OpenSSL_FOUND)
            set(QUESAIL_PRO_HAS_OPENSSL ON)
        endif()
    endif()
    add_subdirectory("${_quesail_pro_dir}" "${CMAKE_BINARY_DIR}/quesail_pro_build")
    set(QUESAIL_PRO_TARGETS quesail_doc_export quesail_sql_engine quesail_migration_pro)
    message(STATUS "Quesail Pro SDK: LOCAL (${_quesail_pro_dir})")
elseif(_quesail_resolved_pro_mode STREQUAL "PREBUILT")
    set(_sdk_archive "${QUESAIL_PRO_ARCHIVE}")
    if(NOT _sdk_archive)
        if(APPLE)
            list(LENGTH CMAKE_OSX_ARCHITECTURES _mac_arch_count)
            if(_mac_arch_count GREATER 1)
                set(_plat "macos-universal")
            elseif(CMAKE_SYSTEM_PROCESSOR MATCHES "arm64|aarch64")
                set(_plat "macos-arm64")
            else()
                set(_plat "macos-x86_64")
            endif()
        elseif(WIN32)
            if(QUESAIL_WIN7)
                set(_plat "win7-x64")
            else()
                set(_plat "windows-x64")
            endif()
        else()
            if(CMAKE_SYSTEM_PROCESSOR MATCHES "arm64|aarch64")
                set(_plat "linux-arm64")
            else()
                set(_plat "linux-x64")
            endif()
        endif()

        file(READ "${CMAKE_CURRENT_SOURCE_DIR}/cmake/pro_sdk_manifest.json" _manifest_json)
        string(JSON _sdk_url ERROR_VARIABLE _url_err GET "${_manifest_json}" "platforms" "${_plat}" "url")
        string(JSON _sdk_mirror ERROR_VARIABLE _mir_err GET "${_manifest_json}" "platforms" "${_plat}" "mirror_url")
        string(JSON _sdk_sha ERROR_VARIABLE _sha_err GET "${_manifest_json}" "platforms" "${_plat}" "sha256")
        if(NOT _sdk_sha)
            message(FATAL_ERROR
                "QUESAIL_PRO_MODE=PREBUILT for platform '${_plat}', but cmake/pro_sdk_manifest.json does not have a published SHA-256 yet. "
                "Provide -DQUESAIL_PRO_ARCHIVE=/path/to/sdk.tar.gz or build pure OSS via -DQUESAIL_PRO_MODE=OFF.")
        endif()
        get_filename_component(_archive_name "${_sdk_url}" NAME)
        set(_sdk_archive "${CMAKE_BINARY_DIR}/_pro_sdk_cache/${_archive_name}")
        if(NOT EXISTS "${_sdk_archive}")
            file(DOWNLOAD "${_sdk_url}" "${_sdk_archive}"
                EXPECTED_HASH "SHA256=${_sdk_sha}"
                STATUS _dl_status
                SHOW_PROGRESS
            )
            list(GET _dl_status 0 _dl_code)
            if(NOT _dl_code EQUAL 0 AND _sdk_mirror)
                file(DOWNLOAD "${_sdk_mirror}" "${_sdk_archive}"
                    EXPECTED_HASH "SHA256=${_sdk_sha}"
                    STATUS _dl_status
                    SHOW_PROGRESS
                )
                list(GET _dl_status 0 _dl_code)
            endif()
            if(NOT _dl_code EQUAL 0)
                file(REMOVE "${_sdk_archive}")
                message(FATAL_ERROR "Failed to download Quesail Pro SDK (${_plat}): ${_dl_status}")
            endif()
        endif()
    endif()

    file(ARCHIVE_EXTRACT INPUT "${_sdk_archive}" DESTINATION "${QUESAIL_PRO_OUTPUT_DIR}")
    set(QUESAIL_PRO_TARGETS "")
    if(WIN32)
        set(_static_ext ".lib")
        set(_static_prefix "")
        if(MINGW)
            set(_static_ext ".a")
            set(_static_prefix "lib")
        endif()
    else()
        set(_static_ext ".a")
        set(_static_prefix "lib")
    endif()
    if(EXISTS "${QUESAIL_PRO_OUTPUT_DIR}/lib/${_static_prefix}quesail_sql_frontend${_static_ext}")
        add_library(quesail_sql_frontend STATIC IMPORTED GLOBAL)
        set_target_properties(quesail_sql_frontend PROPERTIES
            IMPORTED_LOCATION "${QUESAIL_PRO_OUTPUT_DIR}/lib/${_static_prefix}quesail_sql_frontend${_static_ext}"
            INTERFACE_INCLUDE_DIRECTORIES "${QUESAIL_PRO_OUTPUT_DIR}/include;${CMAKE_CURRENT_SOURCE_DIR}/include"
        )
    endif()
    if(EXISTS "${QUESAIL_PRO_OUTPUT_DIR}/lib/${_static_prefix}quesail_sql_optimizer${_static_ext}")
        add_library(quesail_sql_optimizer STATIC IMPORTED GLOBAL)
        set_target_properties(quesail_sql_optimizer PROPERTIES
            IMPORTED_LOCATION "${QUESAIL_PRO_OUTPUT_DIR}/lib/${_static_prefix}quesail_sql_optimizer${_static_ext}"
            INTERFACE_INCLUDE_DIRECTORIES "${QUESAIL_PRO_OUTPUT_DIR}/include;${CMAKE_CURRENT_SOURCE_DIR}/include"
            INTERFACE_LINK_LIBRARIES "quesail_sql_frontend"
        )
    endif()
    if(EXISTS "${QUESAIL_PRO_OUTPUT_DIR}/lib/${_static_prefix}quesail_migration_ir${_static_ext}")
        add_library(quesail_migration_ir STATIC IMPORTED GLOBAL)
        set_target_properties(quesail_migration_ir PROPERTIES
            IMPORTED_LOCATION "${QUESAIL_PRO_OUTPUT_DIR}/lib/${_static_prefix}quesail_migration_ir${_static_ext}"
            INTERFACE_INCLUDE_DIRECTORIES "${QUESAIL_PRO_OUTPUT_DIR}/include;${CMAKE_CURRENT_SOURCE_DIR}/include"
            INTERFACE_LINK_LIBRARIES "${QUESAIL_QT}::Core;quesail_sql_frontend"
        )
    endif()
    message(STATUS "Quesail Pro SDK: PREBUILT (${_sdk_archive})")
else()
    set(QUESAIL_PRO_TARGETS "")
    set(QUESAIL_PRO_LIB_FILES "")
    message(STATUS "Quesail Pro SDK: OFF (pure open-source fallback mode)")
endif()

function(quesail_bundle_pro_libraries target_name)
    if(_quesail_resolved_pro_mode STREQUAL "OFF")
        return()
    endif()
    if(QUESAIL_PRO_TARGETS)
        add_dependencies(${target_name} ${QUESAIL_PRO_TARGETS})
    endif()
    if(APPLE)
        set(_dst_dir "$<TARGET_BUNDLE_DIR:${target_name}>/Contents/Frameworks")
    elseif(WIN32)
        set(_dst_dir "$<TARGET_FILE_DIR:${target_name}>")
    else()
        set(_dst_dir "$<TARGET_FILE_DIR:${target_name}>/../lib")
    endif()
    add_custom_command(TARGET ${target_name} POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory "${_dst_dir}"
    )
    foreach(_lib IN LISTS QUESAIL_PRO_LIB_FILES)
        add_custom_command(TARGET ${target_name} POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "${_lib}" "${_dst_dir}/"
        )
    endforeach()
endfunction()
