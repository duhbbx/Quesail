# Private implementation modules built strictly inside LOCAL/monorepo mode or private CI.
# Public open-source distributions omit the `pro/` directory and fetch prebuilt binaries via QuesailProSdk.cmake.

set(_pro_common_includes
    "${CMAKE_CURRENT_SOURCE_DIR}"
    "${CMAKE_CURRENT_SOURCE_DIR}/common"
    "${CMAKE_CURRENT_SOURCE_DIR}/sql/include"
    "${QUESAIL_ROOT_DIR}/include"
)

add_subdirectory(sql/compiler)
add_subdirectory(sql/optimizer)

if(TARGET ${QUESAIL_QT}::Core)
    add_library(quesail_migration_ir STATIC sql/migration_ir.cpp)
    target_include_directories(quesail_migration_ir PUBLIC
        "${CMAKE_CURRENT_SOURCE_DIR}/sql/include"
        "${QUESAIL_ROOT_DIR}/include"
    )
    target_link_libraries(quesail_migration_ir PUBLIC ${QUESAIL_QT}::Core quesail_sql_frontend)
    set_target_properties(quesail_migration_ir PROPERTIES
        CXX_STANDARD ${CMAKE_CXX_STANDARD}
        CXX_STANDARD_REQUIRED ON
        CXX_EXTENSIONS OFF
        POSITION_INDEPENDENT_CODE ON
        AUTOMOC OFF
    )
endif()

option(QUESAIL_PRO_HAS_OPENSSL "Enable OpenSSL checks in pro libraries" ON)
set(QUESAIL_PRO_LICENSE_PUBKEY_HEX "" CACHE STRING "64-hex-char Ed25519 production verifying public key")

add_library(quesail_pro_guard STATIC
    common/host_guard.cpp
    common/license_core.cpp
)
target_include_directories(quesail_pro_guard PUBLIC ${_pro_common_includes})
target_compile_features(quesail_pro_guard PUBLIC cxx_std_17)
set_target_properties(quesail_pro_guard PROPERTIES
    CXX_STANDARD 17
    CXX_STANDARD_REQUIRED ON
    CXX_EXTENSIONS OFF
    POSITION_INDEPENDENT_CODE ON
    C_VISIBILITY_PRESET hidden
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN ON
    AUTOMOC OFF
)
if(QUESAIL_PRO_ALLOW_TEST_KEY)
    target_compile_definitions(quesail_pro_guard PUBLIC QUESAIL_PRO_ALLOW_TEST_KEY=1)
endif()
if(QUESAIL_PRO_STRICT_HOST_SIGNATURE)
    target_compile_definitions(quesail_pro_guard PUBLIC QUESAIL_PRO_STRICT_HOST_SIGNATURE=1)
endif()
if(NOT "${QUESAIL_PRO_LICENSE_PUBKEY_HEX}" STREQUAL "")
    target_compile_definitions(quesail_pro_guard PRIVATE
        QUESAIL_PRO_LICENSE_PUBKEY_HEX="${QUESAIL_PRO_LICENSE_PUBKEY_HEX}")
endif()
if(QUESAIL_PRO_HAS_OPENSSL)
    target_compile_definitions(quesail_pro_guard PUBLIC QUESAIL_HAS_OPENSSL=1)
    target_link_libraries(quesail_pro_guard PUBLIC OpenSSL::Crypto)
endif()
if(APPLE)
    target_link_libraries(quesail_pro_guard PUBLIC "-framework CoreFoundation" "-framework IOKit")
    if(QUESAIL_PRO_STRICT_HOST_SIGNATURE)
        target_link_libraries(quesail_pro_guard PUBLIC "-framework Security")
    endif()
elseif(WIN32)
    target_link_libraries(quesail_pro_guard PUBLIC advapi32)
endif()

macro(_quesail_configure_pro_shared target_name bootstrap_symbol)
    target_compile_definitions(${target_name} PRIVATE QUESAIL_PRO_BUILDING_DLL=1)
    target_compile_features(${target_name} PRIVATE cxx_std_17)
    set_target_properties(${target_name} PROPERTIES
        CXX_STANDARD 17
        CXX_STANDARD_REQUIRED ON
        CXX_EXTENSIONS OFF
        C_VISIBILITY_PRESET hidden
        CXX_VISIBILITY_PRESET hidden
        VISIBILITY_INLINES_HIDDEN ON
        RUNTIME_OUTPUT_DIRECTORY "${QUESAIL_PRO_OUTPUT_DIR}"
        LIBRARY_OUTPUT_DIRECTORY "${QUESAIL_PRO_OUTPUT_DIR}"
        ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/pro_archives"
    )
    if(WIN32)
        set_target_properties(${target_name} PROPERTIES PREFIX "")
        if(MINGW)
            target_link_options(${target_name} PRIVATE -Wl,--exclude-libs,ALL)
        endif()
    elseif(APPLE)
        set_target_properties(${target_name} PROPERTIES
            INSTALL_NAME_DIR "@loader_path"
            BUILD_WITH_INSTALL_NAME_DIR ON
            INSTALL_RPATH "@loader_path"
            BUILD_WITH_INSTALL_RPATH ON
        )
        target_link_options(${target_name} PRIVATE "-Wl,-exported_symbol,_${bootstrap_symbol}")
    elseif(UNIX)
        set(_ver_script "${CMAKE_CURRENT_BINARY_DIR}/${target_name}.ver")
        file(WRITE "${_ver_script}" "{\n  global: ${bootstrap_symbol};\n  local: *;\n};\n")
        target_link_options(${target_name} PRIVATE
            "-Wl,--version-script=${_ver_script}"
            -Wl,--exclude-libs,ALL
        )
    endif()
    if(NOT MSVC)
        target_compile_options(${target_name} PRIVATE
            -fvisibility=hidden
            -fvisibility-inlines-hidden
            "-ffile-prefix-map=${CMAKE_CURRENT_SOURCE_DIR}=/quesail-pro"
        )
    endif()
endmacro()

# 1. quesail_doc_export shared library
add_library(quesail_doc_export SHARED doc_export/doc_export.cpp)
target_link_libraries(quesail_doc_export PRIVATE quesail_pro_guard ${QUESAIL_QT}::Core ${QUESAIL_QT}::Gui)
set_target_properties(quesail_doc_export PROPERTIES AUTOMOC OFF)
_quesail_configure_pro_shared(quesail_doc_export quesail_doc_export_bootstrap)

# 2. quesail_sql_engine shared library (pure C++17, zero Qt)
add_library(quesail_sql_engine SHARED sql_engine/sql_engine.cpp)
target_link_libraries(quesail_sql_engine PRIVATE quesail_pro_guard quesail_sql_frontend quesail_sql_optimizer)
set_target_properties(quesail_sql_engine PROPERTIES AUTOMOC OFF)
_quesail_configure_pro_shared(quesail_sql_engine quesail_sql_engine_bootstrap)

# 3. quesail_migration_pro shared library
add_library(quesail_migration_pro SHARED migration_pro/migration_pro.cpp)
target_link_libraries(quesail_migration_pro PRIVATE quesail_pro_guard ${QUESAIL_QT}::Core)
set_target_properties(quesail_migration_pro PROPERTIES AUTOMOC OFF)
_quesail_configure_pro_shared(quesail_migration_pro quesail_migration_pro_bootstrap)

# Offline / online Ed25519 license signer tool (private admin binary; never bundled in client app)
if(NOT CMAKE_CROSSCOMPILING)
    add_executable(quesail-license-signer tools/quesail_license_signer.cpp)
    target_link_libraries(quesail-license-signer PRIVATE quesail_pro_guard)
    set_target_properties(quesail-license-signer PROPERTIES
        CXX_STANDARD 17
        CXX_STANDARD_REQUIRED ON
        AUTOMOC OFF
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/pro_tools"
    )
endif()
