# Native database SDK probing (SSH, PostgreSQL, MySQL, OceanBase, ODBC, Oracle ODPI-C),
# Go driver workers, and libvterm dependency for desktop SSH terminal.

include(cmake/QuesailWorkerVersions.cmake)

function(quesail_add_go_worker option_name option_desc worker_id binary_name source_subdir target_name)
    option(${option_name} "${option_desc}" ON)
    if(${option_name} AND NOT CMAKE_CROSSCOMPILING AND NOT QUESAIL_WIN7 AND NOT QUESAIL_HARMONYOS)
        find_program(QUESAIL_GO_EXECUTABLE go)
        if(QUESAIL_GO_EXECUTABLE)
            quesail_worker_version("${worker_id}" worker_ver)
            set(worker_source "${CMAKE_CURRENT_SOURCE_DIR}/${source_subdir}")
            set(worker_executable "${CMAKE_CURRENT_BINARY_DIR}/${binary_name}${CMAKE_EXECUTABLE_SUFFIX}")
            set(go_env CGO_ENABLED=0 GOTOOLCHAIN=local)
            if(APPLE)
                if(CMAKE_OSX_ARCHITECTURES STREQUAL "arm64")
                    list(APPEND go_env GOARCH=arm64)
                elseif(CMAKE_OSX_ARCHITECTURES STREQUAL "x86_64")
                    list(APPEND go_env GOARCH=amd64)
                endif()
            endif()
            add_custom_command(OUTPUT "${worker_executable}"
                COMMAND ${CMAKE_COMMAND} -E env ${go_env}
                    "${QUESAIL_GO_EXECUTABLE}" build -mod=readonly -trimpath -buildvcs=false
                    "-ldflags=-X main.workerVersion=${worker_ver}"
                    -o "${worker_executable}" .
                DEPENDS "${worker_source}/go.mod" "${worker_source}/go.sum" "${worker_source}/main.go" "${QUESAIL_WORKER_VERSIONS_FILE}"
                WORKING_DIRECTORY "${worker_source}" VERBATIM)
            add_custom_target(${target_name} DEPENDS "${worker_executable}")
            add_dependencies(quesail_core ${target_name})
        endif()
    endif()
endfunction()

quesail_add_go_worker(QUESAIL_WITH_NEBULA "Build the NebulaGraph client when Go is available" nebula quesail-nebula-worker apps/tools/nebula_worker quesail_nebula_worker)
quesail_add_go_worker(QUESAIL_WITH_SERVICEBUS_AMQP "Build the Azure Service Bus AMQP data client" servicebus quesail-servicebus-worker apps/tools/servicebus_worker quesail_servicebus_worker)
quesail_add_go_worker(QUESAIL_WITH_MONGO_WORKER "Build the MongoDB / DocumentDB worker when Go is available" mongo quesail-mongo-worker apps/tools/mongo_worker quesail_mongo_worker)
quesail_add_go_worker(QUESAIL_WITH_CASSANDRA_WORKER "Build the Cassandra / ScyllaDB worker when Go is available" cassandra quesail-cassandra-worker apps/tools/cassandra_worker quesail_cassandra_worker)
quesail_add_go_worker(QUESAIL_WITH_KAFKA_WORKER "Build the Kafka worker when Go is available" kafka quesail-kafka-worker apps/tools/kafka_worker quesail_kafka_worker)
quesail_add_go_worker(QUESAIL_WITH_ZOOKEEPER_WORKER "Build the ZooKeeper worker when Go is available" zookeeper quesail-zookeeper-worker apps/tools/zookeeper_worker quesail_zookeeper_worker)

include(cmake/QuesailWindowsDrivers.cmake)

set(QUESAIL_SSH_FOUND FALSE)
if(QUESAIL_WITH_SSH AND NOT CMAKE_CROSSCOMPILING)
    if(PkgConfig_FOUND)
        pkg_check_modules(LIBSSH2 QUIET IMPORTED_TARGET libssh2)
    endif()
    if(LIBSSH2_FOUND)
        target_link_libraries(quesail_core PRIVATE PkgConfig::LIBSSH2)
        target_compile_definitions(quesail_core PRIVATE QUESAIL_HAS_SSH=1)
        set(QUESAIL_SSH_FOUND TRUE)
        if(WIN32)
            target_link_libraries(quesail_core PRIVATE Ws2_32)
        endif()
    else()
        find_path(QUESAIL_SSH2_INCLUDE_DIR libssh2.h)
        find_library(QUESAIL_SSH2_LIB NAMES ssh2 libssh2)
        if(QUESAIL_SSH2_INCLUDE_DIR AND QUESAIL_SSH2_LIB)
            target_include_directories(quesail_core PRIVATE ${QUESAIL_SSH2_INCLUDE_DIR})
            target_link_libraries(quesail_core PRIVATE ${QUESAIL_SSH2_LIB})
            target_compile_definitions(quesail_core PRIVATE QUESAIL_HAS_SSH=1)
            set(QUESAIL_SSH_FOUND TRUE)
            if(WIN32)
                target_link_libraries(quesail_core PRIVATE Ws2_32)
            endif()
        elseif(WIN32 AND QUESAIL_BUNDLE_LIBSSH2)
            quesail_setup_bundled_windows_ssh()
        endif()
    endif()
endif()

if(QUESAIL_WITH_POSTGRES)
    find_package(PostgreSQL QUIET)
    if(PostgreSQL_FOUND)
        if(QUESAIL_DYNAMIC_NATIVE_DRIVERS)
            set(QUESAIL_POSTGRES_PLUGIN_ENABLED TRUE)
            target_compile_definitions(quesail_core PRIVATE QUESAIL_DYNAMIC_NATIVE_DRIVERS=1 QUESAIL_HAS_POSTGRES_PLUGIN=1)
        else()
            target_sources(quesail_core PRIVATE src/drivers/postgres.cpp)
            target_link_libraries(quesail_core PRIVATE PostgreSQL::PostgreSQL)
            target_compile_definitions(quesail_core PRIVATE QUESAIL_HAS_POSTGRES=1)
        endif()
    endif()
endif()

if(QUESAIL_WITH_MYSQL)
    set(quesail_saved_pkg_path "$ENV{PKG_CONFIG_PATH}")
    if(QUESAIL_MYSQL_CLIENT_ROOT)
        if(NOT EXISTS "${QUESAIL_MYSQL_CLIENT_ROOT}/lib/pkgconfig/mysqlclient.pc")
            message(FATAL_ERROR "QUESAIL_MYSQL_CLIENT_ROOT must contain lib/pkgconfig/mysqlclient.pc")
        endif()
        set(ENV{PKG_CONFIG_PATH} "${QUESAIL_MYSQL_CLIENT_ROOT}/lib/pkgconfig:$ENV{PKG_CONFIG_PATH}")
    endif()
    if(NOT "${QUESAIL_LAST_MYSQL_CLIENT_ROOT}" STREQUAL "${QUESAIL_MYSQL_CLIENT_ROOT}")
        unset(__pkg_config_checked_MYSQL CACHE)
        unset(pkgcfg_lib_MYSQL_mysqlclient CACHE)
    endif()
    if(PkgConfig_FOUND)
        pkg_check_modules(MYSQL QUIET IMPORTED_TARGET mysqlclient)
        if(NOT MYSQL_FOUND AND NOT QUESAIL_MYSQL_CLIENT_ROOT)
            pkg_check_modules(MYSQL QUIET IMPORTED_TARGET libmariadb)
        endif()
    endif()
    set(ENV{PKG_CONFIG_PATH} "${quesail_saved_pkg_path}")
    set(QUESAIL_LAST_MYSQL_CLIENT_ROOT "${QUESAIL_MYSQL_CLIENT_ROOT}" CACHE INTERNAL "Selected native MySQL SDK" FORCE)
    set(quesail_mysql_link "")
    set(quesail_mysql_inc "")
    set(QUESAIL_MYSQL_BUNDLED_MARIADB FALSE)
    if(MYSQL_FOUND)
        set(quesail_mysql_link PkgConfig::MYSQL)
    elseif(NOT QUESAIL_MYSQL_CLIENT_ROOT AND NOT CMAKE_CROSSCOMPILING)
        find_path(QUESAIL_MYSQL_INCLUDE_DIR mysql.h PATH_SUFFIXES mysql mariadb)
        find_library(QUESAIL_MYSQL_LIBRARY NAMES mysqlclient mariadb libmysqlclient libmariadb)
        if(QUESAIL_MYSQL_INCLUDE_DIR AND QUESAIL_MYSQL_LIBRARY)
            set(quesail_mysql_link "${QUESAIL_MYSQL_LIBRARY}")
            set(quesail_mysql_inc "${QUESAIL_MYSQL_INCLUDE_DIR}")
            set(MYSQL_FOUND TRUE)
        elseif(WIN32 AND QUESAIL_BUNDLE_MARIADB)
            quesail_setup_bundled_windows_mariadb()
        endif()
    endif()
    if(MYSQL_FOUND AND NOT QUESAIL_MYSQL_BUNDLED_MARIADB)
        set(quesail_mysql_probe_key "${QUESAIL_MYSQL_CLIENT_ROOT}|${quesail_mysql_link}|${quesail_mysql_inc}|${CMAKE_CXX_COMPILER}|plugin-v2")
        if(NOT "${QUESAIL_LAST_MYSQL_PROBE_KEY}" STREQUAL "${quesail_mysql_probe_key}")
            include(CheckCXXSourceCompiles)
            include(CMakePushCheckState)
            cmake_push_check_state(RESET)
            set(CMAKE_REQUIRED_LIBRARIES ${quesail_mysql_link})
            if(quesail_mysql_inc)
                set(CMAKE_REQUIRED_INCLUDES ${quesail_mysql_inc})
            endif()
            foreach(check QUESAIL_MYSQL_ASYNC_API QUESAIL_MYSQL_HAS_SSL_MODE QUESAIL_MYSQL_HAS_SSL_SESSION_DATA QUESAIL_MYSQL_HAS_SNI QUESAIL_MYSQL_HAS_CLIENT_PLUGIN_API QUESAIL_MYSQL_IS_MARIADB)
                unset(${check} CACHE)
            endforeach()
            check_cxx_source_compiles([=[
                #include <mysql.h>
                #ifndef MARIADB_BASE_VERSION
                #error "not mariadb"
                #endif
                int main() { return 0; }
            ]=] QUESAIL_MYSQL_IS_MARIADB)
            check_cxx_source_compiles([=[
                #include <mysql.h>
                int main() {
                    MYSQL *mysql = nullptr;
                    return mysql_next_result_nonblocking(mysql);
                }
            ]=] QUESAIL_MYSQL_ASYNC_API)
            check_cxx_source_compiles([=[
                #include <mysql.h>
                int main() { return int(MYSQL_OPT_SSL_MODE) + int(SSL_MODE_VERIFY_IDENTITY); }
            ]=] QUESAIL_MYSQL_HAS_SSL_MODE)
            check_cxx_source_compiles([=[
                #include <mysql.h>
                int main() {
                    MYSQL *mysql = nullptr;
                    unsigned int length = 0;
                    void *pem = mysql_get_ssl_session_data(mysql, 0, &length);
                    mysql_free_ssl_session_data(mysql, pem);
                    return 0;
                }
            ]=] QUESAIL_MYSQL_HAS_SSL_SESSION_DATA)
            if(QUESAIL_MYSQL_ASYNC_API)
                check_cxx_source_compiles([=[
                    #include <mysql.h>
                    int main() { return MYSQL_OPT_TLS_SNI_SERVERNAME; }
                ]=] QUESAIL_MYSQL_HAS_SNI)
            endif()
            check_cxx_source_compiles([=[
                #include <mysql.h>
                #include <mysql/client_plugin.h>
                int main() {
                    st_mysql_client_plugin_AUTHENTICATION plugin{};
                    plugin.type = MYSQL_CLIENT_AUTHENTICATION_PLUGIN;
                    plugin.interface_version = MYSQL_CLIENT_AUTHENTICATION_PLUGIN_INTERFACE_VERSION;
                    plugin.name = "mysql_native_password";
                    MYSQL *mysql = nullptr;
                    auto *registered = mysql_client_register_plugin(
                        mysql, reinterpret_cast<struct st_mysql_client_plugin*>(&plugin));
                    return registered ? 0 : 1;
                }
            ]=] QUESAIL_MYSQL_HAS_CLIENT_PLUGIN_API)
            cmake_pop_check_state()
            set(QUESAIL_LAST_MYSQL_PROBE_KEY "${quesail_mysql_probe_key}" CACHE INTERNAL "Last MySQL capability probe key" FORCE)
        endif()
        if(QUESAIL_DYNAMIC_NATIVE_DRIVERS)
            set(QUESAIL_MYSQL_PLUGIN_ENABLED TRUE)
            set(QUESAIL_MYSQL_PLUGIN_LINK ${quesail_mysql_link})
            set(QUESAIL_MYSQL_PLUGIN_INC ${quesail_mysql_inc})
            set(QUESAIL_MYSQL_PLUGIN_DEFS "")
            set(QUESAIL_MYSQL_PLUGIN_NEEDS_OPENSSL FALSE)
            if(QUESAIL_MYSQL_ASYNC_API)
                list(APPEND QUESAIL_MYSQL_PLUGIN_DEFS QUESAIL_MYSQL_HAS_NONBLOCKING=1)
            endif()
            if(QUESAIL_MYSQL_HAS_SSL_MODE)
                list(APPEND QUESAIL_MYSQL_PLUGIN_DEFS QUESAIL_MYSQL_HAS_SSL_MODE=1)
            endif()
            if(QUESAIL_MYSQL_HAS_SSL_SESSION_DATA)
                list(APPEND QUESAIL_MYSQL_PLUGIN_DEFS QUESAIL_MYSQL_HAS_SSL_SESSION_DATA=1)
            endif()
            if(QUESAIL_MYSQL_HAS_SNI)
                list(APPEND QUESAIL_MYSQL_PLUGIN_DEFS QUESAIL_MYSQL_HAS_SNI=1)
            endif()
            if(QUESAIL_MYSQL_HAS_CLIENT_PLUGIN_API)
                list(APPEND QUESAIL_MYSQL_PLUGIN_DEFS QUESAIL_MYSQL_HAS_CLIENT_PLUGIN_API=1)
            endif()
            if(QUESAIL_MYSQL_HAS_SSL_SESSION_DATA OR (QUESAIL_MYSQL_HAS_CLIENT_PLUGIN_API AND NOT QUESAIL_MYSQL_IS_MARIADB))
                find_package(OpenSSL REQUIRED)
                set(QUESAIL_MYSQL_PLUGIN_NEEDS_OPENSSL TRUE)
                list(APPEND QUESAIL_MYSQL_PLUGIN_DEFS QUESAIL_HAS_OPENSSL_CRYPTO=1)
            endif()
            target_compile_definitions(quesail_core PRIVATE QUESAIL_DYNAMIC_NATIVE_DRIVERS=1 QUESAIL_HAS_MYSQL_PLUGIN=1)
        else()
            target_sources(quesail_core PRIVATE src/drivers/mysql.cpp)
            target_link_libraries(quesail_core PRIVATE ${quesail_mysql_link})
            if(quesail_mysql_inc)
                target_include_directories(quesail_core PRIVATE ${quesail_mysql_inc})
            endif()
            target_compile_definitions(quesail_core PRIVATE QUESAIL_HAS_MYSQL=1)
            if(QUESAIL_MYSQL_ASYNC_API)
                target_compile_definitions(quesail_core PRIVATE QUESAIL_MYSQL_HAS_NONBLOCKING=1)
            endif()
            if(QUESAIL_MYSQL_HAS_SSL_MODE)
                target_compile_definitions(quesail_core PRIVATE QUESAIL_MYSQL_HAS_SSL_MODE=1)
            endif()
            if(QUESAIL_MYSQL_HAS_SSL_SESSION_DATA)
                target_compile_definitions(quesail_core PRIVATE QUESAIL_MYSQL_HAS_SSL_SESSION_DATA=1)
            endif()
            if(QUESAIL_MYSQL_HAS_SNI)
                target_compile_definitions(quesail_core PRIVATE QUESAIL_MYSQL_HAS_SNI=1)
            endif()
            if(QUESAIL_MYSQL_HAS_CLIENT_PLUGIN_API)
                target_compile_definitions(quesail_core PRIVATE QUESAIL_MYSQL_HAS_CLIENT_PLUGIN_API=1)
            endif()
            if(QUESAIL_MYSQL_HAS_SSL_SESSION_DATA OR (QUESAIL_MYSQL_HAS_CLIENT_PLUGIN_API AND NOT QUESAIL_MYSQL_IS_MARIADB))
                find_package(OpenSSL REQUIRED)
                target_link_libraries(quesail_core PRIVATE OpenSSL::SSL OpenSSL::Crypto)
                target_include_directories(quesail_core BEFORE PRIVATE ${OPENSSL_INCLUDE_DIR})
                target_compile_definitions(quesail_core PRIVATE QUESAIL_HAS_OPENSSL_CRYPTO=1)
            endif()
        endif()
    endif()
endif()

set(QUESAIL_OCEANBASE_CLIENT_ROOT "" CACHE PATH "Official OceanBase Connector/C SDK directory")
if(APPLE AND NOT QUESAIL_OCEANBASE_CLIENT_ROOT AND EXISTS "${CMAKE_SOURCE_DIR}/.cache/oceanbase-sdk/lib/libobclnt.dylib")
    set(QUESAIL_OCEANBASE_CLIENT_ROOT "${CMAKE_SOURCE_DIR}/.cache/oceanbase-sdk" CACHE PATH "Official OceanBase Connector/C SDK directory" FORCE)
endif()
if(QUESAIL_OCEANBASE_CLIENT_ROOT)
    find_file(QUESAIL_OCEANBASE_LIBRARY NAMES libobclnt.dylib libobclnt.so libobclnt.dll obclnt.dll
        PATHS "${QUESAIL_OCEANBASE_CLIENT_ROOT}/lib" "${QUESAIL_OCEANBASE_CLIENT_ROOT}/bin"
        NO_DEFAULT_PATH NO_CACHE REQUIRED)
    set(quesail_obclient_name "libquesail-obclient${CMAKE_SHARED_LIBRARY_SUFFIX}")
    set(quesail_obclient_runtime "${CMAKE_BINARY_DIR}/${quesail_obclient_name}")
    file(COPY_FILE "${QUESAIL_OCEANBASE_LIBRARY}" "${quesail_obclient_runtime}" ONLY_IF_DIFFERENT)
    target_compile_definitions(quesail_core PRIVATE QUESAIL_HAS_OCEANBASE_ORACLE=1
        QUESAIL_OCEANBASE_MYSQL_HEADER="${QUESAIL_OCEANBASE_CLIENT_ROOT}/include/mysql.h"
        QUESAIL_OCEANBASE_LIBRARY_NAME="${quesail_obclient_name}")
    target_sources(quesail_core PRIVATE src/drivers/oceanbase_oracle.cpp)
    if(WIN32)
        target_link_libraries(quesail_core PRIVATE Ws2_32)
    endif()
endif()

option(QUESAIL_WITH_ORACLE "Enable Oracle's ODPI-C (requires OCI at runtime)" ON)
option(QUESAIL_WITH_SQLSERVER "Enable Microsoft ODBC adapter" ON)
if(QUESAIL_WITH_SQLSERVER)
    find_package(ODBC QUIET)
    if(ODBC_FOUND)
        if(QUESAIL_DYNAMIC_NATIVE_DRIVERS)
            set(QUESAIL_ODBC_PLUGIN_ENABLED TRUE)
            target_compile_definitions(quesail_core PRIVATE QUESAIL_DYNAMIC_NATIVE_DRIVERS=1)
        else()
            target_sources(quesail_core PRIVATE src/drivers/sqlserver.cpp)
            target_link_libraries(quesail_core PRIVATE ODBC::ODBC)
            target_compile_definitions(quesail_core PRIVATE QUESAIL_HAS_SQLSERVER=1)
        endif()
    endif()
endif()

if(QUESAIL_WITH_ORACLE)
    include(FetchContent)
    FetchContent_Declare(odpi
        URL https://codeload.github.com/oracle/odpi/tar.gz/c0bb1328c4d535743a64f08ec51fb822c2bbcc1e
        URL_HASH SHA256=4bc7b90274be805afce5e7d10ccea92c4ae949ab85794de2cea9e1b4f8eff8e0
        DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
    FetchContent_MakeAvailable(odpi)
    add_library(quesail_odpi STATIC ${odpi_SOURCE_DIR}/embed/dpi.c)
    set_target_properties(quesail_odpi PROPERTIES POSITION_INDEPENDENT_CODE ON C_VISIBILITY_PRESET hidden AUTOMOC OFF AUTOUIC OFF AUTORCC OFF)
    target_include_directories(quesail_odpi PUBLIC ${odpi_SOURCE_DIR}/include)
    target_link_libraries(quesail_odpi PRIVATE ${CMAKE_DL_LIBS})
    if(NOT WIN32)
        target_link_libraries(quesail_odpi PRIVATE Threads::Threads)
    endif()
    if(QUESAIL_DYNAMIC_NATIVE_DRIVERS)
        set(QUESAIL_ORACLE_PLUGIN_ENABLED TRUE)
        target_compile_definitions(quesail_core PRIVATE QUESAIL_DYNAMIC_NATIVE_DRIVERS=1 QUESAIL_HAS_ORACLE_PLUGIN=1)
    else()
        target_sources(quesail_core PRIVATE src/drivers/oracle.cpp)
        target_link_libraries(quesail_core PRIVATE quesail_odpi)
        target_compile_definitions(quesail_core PRIVATE QUESAIL_HAS_ORACLE=1)
    endif()
endif()

include(FetchContent)
FetchContent_Declare(quesail_vterm
    URL https://www.leonerd.org.uk/code/libvterm/libvterm-0.3.3.tar.gz
    URL_HASH SHA256=09156f43dd2128bd347cbeebe50d9a571d32c64e0cf18d211197946aff7226e0
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
FetchContent_MakeAvailable(quesail_vterm)
set(vterm_src "${quesail_vterm_SOURCE_DIR}/src")
add_library(quesail_vterm STATIC
    "${vterm_src}/encoding.c" "${vterm_src}/keyboard.c" "${vterm_src}/mouse.c"
    "${vterm_src}/parser.c" "${vterm_src}/pen.c" "${vterm_src}/screen.c"
    "${vterm_src}/state.c" "${vterm_src}/unicode.c" "${vterm_src}/vterm.c")
target_include_directories(quesail_vterm PUBLIC "${quesail_vterm_SOURCE_DIR}/include")
set_target_properties(quesail_vterm PROPERTIES C_STANDARD 99 POSITION_INDEPENDENT_CODE ON
    AUTOMOC OFF AUTOUIC OFF AUTORCC OFF)
