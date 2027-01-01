# Lazy-loaded C ABI v1 native driver plugins (ODBC, Redis, and deterministic SQLite sample).

if(NOT QUESAIL_DYNAMIC_NATIVE_DRIVERS)
    return()
endif()

set(QUESAIL_DRIVER_PLUGINS_DIR "${CMAKE_BINARY_DIR}/plugins/drivers")
set(QUESAIL_TEST_DRIVER_PLUGINS_DIR "${CMAKE_BINARY_DIR}/plugins/drivers-test")

function(quesail_add_driver_plugin target_name output_dir manifest_in)
    cmake_parse_arguments(ARG "" "OUTPUT_NAME" "SOURCES;LIBS;INCLUDES;DEFS" ${ARGN})
    add_library(${target_name} SHARED ${ARG_SOURCES})
    set_target_properties(${target_name} PROPERTIES
        AUTOMOC OFF AUTOUIC OFF AUTORCC OFF
        CXX_VISIBILITY_PRESET hidden
        VISIBILITY_INLINES_HIDDEN ON
        OUTPUT_NAME "${ARG_OUTPUT_NAME}"
        LIBRARY_OUTPUT_DIRECTORY "${output_dir}"
        RUNTIME_OUTPUT_DIRECTORY "${output_dir}")
    foreach(config Debug Release RelWithDebInfo MinSizeRel)
        string(TOUPPER "${config}" upper)
        set_target_properties(${target_name} PROPERTIES
            LIBRARY_OUTPUT_DIRECTORY_${upper} "${output_dir}"
            RUNTIME_OUTPUT_DIRECTORY_${upper} "${output_dir}")
    endforeach()
    if(APPLE)
        set_target_properties(${target_name} PROPERTIES
            BUILD_RPATH "@loader_path/../..;@loader_path/.."
            INSTALL_RPATH "@loader_path/../../Frameworks;@loader_path/../..")
    elseif(UNIX)
        set_target_properties(${target_name} PROPERTIES
            BUILD_RPATH "$ORIGIN/../..;$ORIGIN/.."
            INSTALL_RPATH "$ORIGIN/../..;$ORIGIN/..")
    endif()
    target_include_directories(${target_name} PRIVATE
        "${CMAKE_SOURCE_DIR}/include"
        "${CMAKE_SOURCE_DIR}/src/drivers"
        "${CMAKE_SOURCE_DIR}/src/core"
        ${ARG_INCLUDES})
    if(ARG_DEFS)
        target_compile_definitions(${target_name} PRIVATE ${ARG_DEFS})
    endif()
    target_link_libraries(${target_name} PRIVATE quesail_core ${ARG_LIBS})

    get_filename_component(_manifest_name "${manifest_in}" NAME)
    string(REGEX REPLACE "\\.in$" "" _manifest_out_name "${_manifest_name}")
    file(READ "${manifest_in}" _manifest_template)
    string(REPLACE "@PLUGIN_LIBRARY_FILE@" "$<TARGET_FILE_NAME:${target_name}>" _manifest_content "${_manifest_template}")
    file(GENERATE OUTPUT "${output_dir}/${_manifest_out_name}" CONTENT "${_manifest_content}")
endfunction()

set(_quesail_built_plugins "")
set(_quesail_built_plugin_manifests "")

if(QUESAIL_POSTGRES_PLUGIN_ENABLED)
    set(_quesail_pg_plugin_libs PostgreSQL::PostgreSQL ${QUESAIL_QT}::Network)
    if(QUESAIL_QT STREQUAL "Qt6")
        list(APPEND _quesail_pg_plugin_libs Qt6::Core5Compat)
    endif()
    quesail_add_driver_plugin(quesail_driver_postgres
        "${QUESAIL_DRIVER_PLUGINS_DIR}"
        "${CMAKE_SOURCE_DIR}/src/drivers/plugins/postgres.driver.json.in"
        OUTPUT_NAME "quesail_driver_postgres"
        SOURCES
            src/drivers/plugins/postgres_driver_plugin.cpp
            src/drivers/postgres.cpp
        DEFS QUESAIL_HAS_POSTGRES=1
        LIBS ${_quesail_pg_plugin_libs})
    list(APPEND _quesail_built_plugins quesail_driver_postgres)
    list(APPEND _quesail_built_plugin_manifests "${QUESAIL_DRIVER_PLUGINS_DIR}/postgres.driver.json")
endif()

if(QUESAIL_MYSQL_PLUGIN_ENABLED)
    set(_quesail_my_plugin_libs ${QUESAIL_MYSQL_PLUGIN_LINK} ${QUESAIL_QT}::Network)
    set(_quesail_my_plugin_incs ${QUESAIL_MYSQL_PLUGIN_INC})
    if(QUESAIL_QT STREQUAL "Qt6")
        list(APPEND _quesail_my_plugin_libs Qt6::Core5Compat)
    endif()
    if(QUESAIL_MYSQL_PLUGIN_NEEDS_OPENSSL)
        list(APPEND _quesail_my_plugin_libs OpenSSL::SSL OpenSSL::Crypto)
        list(APPEND _quesail_my_plugin_incs ${OPENSSL_INCLUDE_DIR})
    endif()
    quesail_add_driver_plugin(quesail_driver_mysql
        "${QUESAIL_DRIVER_PLUGINS_DIR}"
        "${CMAKE_SOURCE_DIR}/src/drivers/plugins/mysql.driver.json.in"
        OUTPUT_NAME "quesail_driver_mysql"
        SOURCES
            src/drivers/plugins/mysql_driver_plugin.cpp
            src/drivers/mysql.cpp
        INCLUDES ${_quesail_my_plugin_incs}
        DEFS QUESAIL_HAS_MYSQL=1 ${QUESAIL_MYSQL_PLUGIN_DEFS}
        LIBS ${_quesail_my_plugin_libs})
    list(APPEND _quesail_built_plugins quesail_driver_mysql)
    list(APPEND _quesail_built_plugin_manifests "${QUESAIL_DRIVER_PLUGINS_DIR}/mysql.driver.json")
endif()

if(QUESAIL_ODBC_PLUGIN_ENABLED)
    quesail_add_driver_plugin(quesail_driver_odbc
        "${QUESAIL_DRIVER_PLUGINS_DIR}"
        "${CMAKE_SOURCE_DIR}/src/drivers/plugins/odbc.driver.json.in"
        OUTPUT_NAME "quesail_driver_odbc"
        SOURCES
            src/drivers/plugins/odbc_driver_plugin.cpp
            src/drivers/sqlserver.cpp
        LIBS ODBC::ODBC)
    list(APPEND _quesail_built_plugins quesail_driver_odbc)
    list(APPEND _quesail_built_plugin_manifests "${QUESAIL_DRIVER_PLUGINS_DIR}/odbc.driver.json")
endif()

if(QUESAIL_REDIS_PLUGIN_ENABLED)
    set(_quesail_redis_plugin_libs ${QUESAIL_REDIS_PLUGIN_LIBRARY} ${QUESAIL_QT}::Network)
    if(QUESAIL_QT STREQUAL "Qt6")
        list(APPEND _quesail_redis_plugin_libs Qt6::Core5Compat)
    endif()
    quesail_add_driver_plugin(quesail_driver_redis
        "${QUESAIL_DRIVER_PLUGINS_DIR}"
        "${CMAKE_SOURCE_DIR}/src/drivers/plugins/redis.driver.json.in"
        OUTPUT_NAME "quesail_driver_redis"
        SOURCES
            src/drivers/plugins/redis_driver_plugin.cpp
            src/drivers/redis.cpp
        LIBS ${_quesail_redis_plugin_libs})
    list(APPEND _quesail_built_plugins quesail_driver_redis)
    list(APPEND _quesail_built_plugin_manifests "${QUESAIL_DRIVER_PLUGINS_DIR}/redis.driver.json")
endif()

if(QUESAIL_ORACLE_PLUGIN_ENABLED)
    set(_quesail_oracle_plugin_libs quesail_odpi ${QUESAIL_QT}::Network)
    if(QUESAIL_QT STREQUAL "Qt6")
        list(APPEND _quesail_oracle_plugin_libs Qt6::Core5Compat)
    endif()
    quesail_add_driver_plugin(quesail_driver_oracle
        "${QUESAIL_DRIVER_PLUGINS_DIR}"
        "${CMAKE_SOURCE_DIR}/src/drivers/plugins/oracle.driver.json.in"
        OUTPUT_NAME "quesail_driver_oracle"
        SOURCES
            src/drivers/plugins/oracle_driver_plugin.cpp
            src/drivers/oracle.cpp
        DEFS QUESAIL_HAS_ORACLE=1
        LIBS ${_quesail_oracle_plugin_libs})
    list(APPEND _quesail_built_plugins quesail_driver_oracle)
    list(APPEND _quesail_built_plugin_manifests "${QUESAIL_DRIVER_PLUGINS_DIR}/oracle.driver.json")
endif()

set(QUESAIL_BUILT_DRIVER_PLUGINS ${_quesail_built_plugins})
set(QUESAIL_BUILT_DRIVER_MANIFESTS ${_quesail_built_plugin_manifests})

if(_quesail_built_plugins)
    add_custom_target(quesail_driver_plugins ALL DEPENDS ${_quesail_built_plugins})
endif()

if(BUILD_TESTING AND QUESAIL_BUILD_TESTS)
    quesail_add_driver_plugin(quesail_driver_sqlite_sample
        "${QUESAIL_TEST_DRIVER_PLUGINS_DIR}"
        "${CMAKE_SOURCE_DIR}/src/drivers/plugins/sqlite_sample.driver.json.in"
        OUTPUT_NAME "quesail_driver_sqlite_sample"
        SOURCES
            src/drivers/plugins/sqlite_sample_plugin.cpp
        LIBS SQLite::SQLite3)
endif()
