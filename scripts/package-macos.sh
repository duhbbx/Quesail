#!/usr/bin/env bash
set -euo pipefail
project_dir="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$project_dir"
build_dir="${QUESAIL_BUILD_DIR:-build}"
package_dir="${QUESAIL_PACKAGE_DIR:-$project_dir/dist}"
cmake --build "$build_dir" --target quesail quesail-cli --parallel "${QUESAIL_JOBS:-6}"
stage_dir="$package_dir/Quesail.app"
if [[ -e "$stage_dir" ]]; then rm -rf -- "$stage_dir"; fi
mkdir -p "$package_dir"
ditto "$build_dir/quesail.app" "$stage_dir"
ditto "$build_dir/quesail-cli" "$stage_dir/Contents/MacOS/quesail-cli"
jdbc_bundle="$stage_dir/Contents/Resources/jdbc"
if [[ -d "$jdbc_bundle" ]]; then
  cmake -E rm -rf "$jdbc_bundle"
fi
qtpaths_executable="${QUESAIL_QTPATHS:-qtpaths}"
plugin_dir="$("$qtpaths_executable" --query QT_INSTALL_PLUGINS)"
qt_lib_dir="$("$qtpaths_executable" --query QT_INSTALL_LIBS)"
mkdir -p "$stage_dir/Contents/PlugIns/platforms" "$stage_dir/Contents/PlugIns/styles" "$stage_dir/Contents/PlugIns/iconengines" "$stage_dir/Contents/PlugIns/tls"
for plugin in platforms/libqcocoa.dylib styles/libqmacstyle.dylib iconengines/libqsvgicon.dylib tls/libqsecuretransportbackend.dylib; do
  ditto "$plugin_dir/$plugin" "$stage_dir/Contents/PlugIns/$plugin"
done
deploy_args=("-libpath=$qt_lib_dir")
duckdb_library="$(sed -n 's/^QUESAIL_DUCKDB_LIBRARY:FILEPATH=//p' "$build_dir/CMakeCache.txt")"
iotdb_library="$(sed -n 's/^QUESAIL_IOTDB_LIBRARY:FILEPATH=//p' "$build_dir/CMakeCache.txt")"
iotdb_root="$(sed -n 's/^QUESAIL_IOTDB_ROOT:PATH=//p' "$build_dir/CMakeCache.txt")"
if [[ -f "$iotdb_library" ]]; then
  deploy_args+=("-libpath=$(dirname "$iotdb_library")")
fi
cassandra_library="$(sed -n 's/^QUESAIL_CASSANDRA_LIBRARY:FILEPATH=//p' "$build_dir/CMakeCache.txt")"
cassandra_root="$(sed -n 's/^QUESAIL_CASSANDRA_ROOT:PATH=//p' "$build_dir/CMakeCache.txt")"
if [[ -f "$cassandra_library" ]]; then
  deploy_args+=("-libpath=$(dirname "$cassandra_library")")
fi
ignite_library="$(sed -n 's/^QUESAIL_IGNITE3_LIBRARY:FILEPATH=//p' "$build_dir/CMakeCache.txt")"
ignite_root="$(sed -n 's/^QUESAIL_IGNITE3_ROOT:PATH=//p' "$build_dir/CMakeCache.txt")"
if [[ -f "$ignite_library" ]]; then
  deploy_args+=("-libpath=$(dirname "$ignite_library")")
fi
zoo_library="$(sed -n 's/^QUESAIL_ZOOKEEPER_LIBRARY:FILEPATH=//p' "$build_dir/CMakeCache.txt")"
zoo_root="$(sed -n 's/^QUESAIL_ZOOKEEPER_ROOT:PATH=//p' "$build_dir/CMakeCache.txt")"
if [[ -f "$zoo_library" ]]; then
  deploy_args+=("-libpath=$(dirname "$zoo_library")")
fi
kafka_root="$(sed -n 's/^QUESAIL_RDKAFKA_ROOT:PATH=//p' "$build_dir/CMakeCache.txt")"
if [[ -n "$kafka_root" ]]; then
  for kafka_lib in "$kafka_root/lib" "$kafka_root/lib64"; do
    if [[ -d "$kafka_lib" ]]; then deploy_args+=("-libpath=$kafka_lib"); fi
  done
fi
mongoc_config="$(sed -n 's/^mongoc_DIR:PATH=//p' "$build_dir/CMakeCache.txt")"
if [[ -f "$duckdb_library" ]]; then
  deploy_args+=("-libpath=$(dirname "$duckdb_library")")
fi
if [[ -d "$mongoc_config" ]]; then
  deploy_args+=("-libpath=$(cd "$mongoc_config/../.." && pwd)")
fi
# Add Homebrew prefixes for native drivers (libssh2, libpq, mysql-client, openssl, zstd) and QtSvg.
for brew_prefix in /opt/homebrew/opt /usr/local/opt; do
  for pkg in qtsvg mysql-client mariadb-connector-c libpq libssh2 openssl@3 zstd brotli; do
    if [[ -d "$brew_prefix/$pkg/lib" ]]; then
      deploy_args+=("-libpath=$brew_prefix/$pkg/lib")
    fi
  done
done
if [[ -n "${QUESAIL_MACOS_EXTRA_LIBPATHS:-}" ]]; then
  IFS=':' read -r -a extra_libpaths <<< "$QUESAIL_MACOS_EXTRA_LIBPATHS"
  for extra_lp in "${extra_libpaths[@]}"; do
    if [[ -d "$extra_lp" ]]; then
      deploy_args+=("-libpath=$extra_lp")
    fi
  done
fi
quesail_cli="$stage_dir/Contents/MacOS/quesail-cli"
other_binaries=("-executable=$quesail_cli")
quesail_binary="$stage_dir/Contents/MacOS/quesail"
frameworks_dir="$stage_dir/Contents/Frameworks"
mkdir -p "$frameworks_dir"
shared_core_libs=()
for core_lib_name in libquesail_core.dylib libquesail_sql_syntax.dylib libquesail_sql_sema.dylib libquesail_sql_ir.dylib libquesail_sql_ide.dylib libquesail_sql_optimizer.dylib libquesail_sql_lint.dylib libquesail_sql_lsp.dylib; do
  if [[ -f "$build_dir/$core_lib_name" ]]; then
    ditto "$build_dir/$core_lib_name" "$frameworks_dir/$core_lib_name"
    install_name_tool -id "@rpath/$core_lib_name" "$frameworks_dir/$core_lib_name"
    other_binaries+=("-executable=$frameworks_dir/$core_lib_name")
    shared_core_libs+=("$frameworks_dir/$core_lib_name")
  fi
done
if [[ -f "$build_dir/firebird/lib/libfbclient.dylib" ]] &&
   otool -L "$quesail_binary" "$frameworks_dir"/libquesail_*.dylib 2>/dev/null | grep -Fq '@rpath/firebird/lib/libfbclient.dylib'; then
  ditto "$build_dir/firebird" "$frameworks_dir/firebird"
fi
build_rpath="$(cd "$build_dir" && pwd -P)"
for rpath in "$build_rpath" "$build_dir" "$build_rpath/firebird/lib"; do
  for binary in "$quesail_binary" "$quesail_cli" ${shared_core_libs[@]+"${shared_core_libs[@]}"}; do
    while otool -l "$binary" | grep -F "path $rpath " >/dev/null; do
      install_name_tool -delete_rpath "$rpath" "$binary"
    done
  done
done
for binary in "$quesail_binary" "$quesail_cli"; do
  if ! otool -l "$binary" | grep -F "path @executable_path/../Frameworks " >/dev/null; then
    install_name_tool -add_rpath "@executable_path/../Frameworks" "$binary"
  fi
done
for shared_lib in ${shared_core_libs[@]+"${shared_core_libs[@]}"}; do
  if ! otool -l "$shared_lib" | grep -F "path @loader_path " >/dev/null; then
    install_name_tool -add_rpath "@loader_path" "$shared_lib"
  fi
done
obclient="$stage_dir/Contents/Frameworks/libquesail-obclient.dylib"
if [[ -f "$obclient" ]]; then
  install_name_tool -id "@loader_path/libquesail-obclient.dylib" "$obclient"
  other_binaries+=("-executable=$obclient")
fi
macdeployqt "$stage_dir" -no-plugins -verbose=1 ${other_binaries[@]+"${other_binaries[@]}"} \
  "-executable=$stage_dir/Contents/PlugIns/platforms/libqcocoa.dylib" \
  "-executable=$stage_dir/Contents/PlugIns/styles/libqmacstyle.dylib" \
  "-executable=$stage_dir/Contents/PlugIns/iconengines/libqsvgicon.dylib" \
  "-executable=$stage_dir/Contents/PlugIns/tls/libqsecuretransportbackend.dylib" \
  "${deploy_args[@]}"
for fw_dylib in "$frameworks_dir"/*.dylib; do
  [[ -f "$fw_dylib" ]] || continue
  fw_id="$(otool -D "$fw_dylib" | tail -n 1)"
  if [[ -n "$fw_id" && "$fw_id" != @* && "$fw_id" != /usr/lib/* && "$fw_id" != /System/* ]]; then
    install_name_tool -id "@rpath/$(basename "$fw_dylib")" "$fw_dylib"
  fi
done
for binary in "$quesail_binary" "$quesail_cli" ${shared_core_libs[@]+"${shared_core_libs[@]}"} "$frameworks_dir"/*.dylib; do
  [[ -f "$binary" ]] || continue
  if otool -L "$binary" | grep -F "$build_rpath" >/dev/null; then
    echo "ERROR: $binary still references build path $build_rpath" >&2
    otool -L "$binary" >&2
    exit 1
  fi
  if otool -L "$binary" | grep -E '^[[:space:]]+(/opt/homebrew/|/usr/local/)' >/dev/null; then
    echo "ERROR: $binary still references an unbundled Homebrew library:" >&2
    otool -L "$binary" | grep -E '^[[:space:]]+(/opt/homebrew/|/usr/local/)' >&2
    exit 1
  fi
  if [[ -n "${QUESAIL_MACOS_MARIADB_ROOT:-}" ]] && otool -L "$binary" | grep -F "$QUESAIL_MACOS_MARIADB_ROOT" >/dev/null; then
    echo "ERROR: $binary still references cached MariaDB prefix $QUESAIL_MACOS_MARIADB_ROOT" >&2
    otool -L "$binary" | grep -F "$QUESAIL_MACOS_MARIADB_ROOT" >&2
    exit 1
  fi
done
if grep -q '^QUESAIL_WITH_JDBC:BOOL=ON$' "$build_dir/CMakeCache.txt"; then
  mkdir -p "$jdbc_bundle"
  ditto "$build_dir/jdbc/quesail-jdbc-bridge.jar" "$jdbc_bundle/quesail-jdbc-bridge.jar"
fi
mkdir -p "$stage_dir/Contents/Resources/translations"
ditto "$("$qtpaths_executable" --query QT_INSTALL_TRANSLATIONS)/qtbase_zh_CN.qm" "$stage_dir/Contents/Resources/translations/qtbase_zh_CN.qm"
if [[ -d "$build_dir/i18n" ]]; then
  ditto "$build_dir/i18n" "$stage_dir/Contents/Resources/i18n"
fi
version="$(/usr/libexec/PlistBuddy -c 'Print CFBundleShortVersionString' "$stage_dir/Contents/Info.plist")"
version_suffix="$(sed -nE 's/^QUESAIL_VERSION_SUFFIX:STRING=(.*)$/\1/p' "$build_dir/CMakeCache.txt" | head -n 1)"
full_version="$version${version_suffix:+-$version_suffix}"
if [[ -f "docs/release-$full_version.md" ]]; then
  ditto "docs/release-$full_version.md" "$stage_dir/Contents/Resources/release-notes.md"
elif [[ -f "docs/release-$version.md" ]]; then
  ditto "docs/release-$version.md" "$stage_dir/Contents/Resources/release-notes.md"
fi
mkdir -p "$stage_dir/Contents/Resources/licenses"
ditto LICENSE "$stage_dir/Contents/Resources/licenses/Quesail-LICENSE"
ditto NOTICE "$stage_dir/Contents/Resources/licenses/Quesail-NOTICE"
ditto resources/database-icons/LICENSE "$stage_dir/Contents/Resources/licenses/DBX-database-icons-LICENSE"
ditto resources/navigation-icons/LICENSE "$stage_dir/Contents/Resources/licenses/Lucide-LICENSE"
ditto resources/navigation-icons/NOTICE "$stage_dir/Contents/Resources/licenses/Lucide-icons-NOTICE"
if [[ -n "$kafka_root" ]]; then
  for notice in "$kafka_root/share/licenses/librdkafka/"LICENSE*.txt; do
    if [[ -f "$notice" ]]; then
      ditto "$notice" "$stage_dir/Contents/Resources/licenses/librdkafka-$(basename "$notice")"
    fi
  done
fi
if [[ -n "$iotdb_root" ]]; then
  for notice in "$iotdb_root/share/licenses/iotdb/LICENSE" "$iotdb_root/share/licenses/iotdb/NOTICE"; do
    if [[ -f "$notice" ]]; then
      ditto "$notice" "$stage_dir/Contents/Resources/licenses/IoTDB-$(basename "$notice")"
    fi
  done
fi
if [[ -n "$cassandra_root" && -f "$cassandra_root/share/licenses/cassandra/LICENSE.txt" ]]; then
  ditto "$cassandra_root/share/licenses/cassandra/LICENSE.txt" "$stage_dir/Contents/Resources/licenses/Cassandra-Cpp-LICENSE.txt"
fi
if [[ -n "$ignite_root" ]]; then
  for notice in "$ignite_root/share/licenses/ignite3/LICENSE" "$ignite_root/share/licenses/ignite3/NOTICE"; do
    if [[ -f "$notice" ]]; then
      ditto "$notice" "$stage_dir/Contents/Resources/licenses/ignite3-$(basename "$notice")"
    fi
  done
fi
if [[ -n "$zoo_root" ]]; then
  for notice in "$zoo_root/share/licenses/zookeeper/LICENSE" "$zoo_root/share/licenses/zookeeper/NOTICE.txt"; do
    if [[ -f "$notice" ]]; then
      ditto "$notice" "$stage_dir/Contents/Resources/licenses/zookeeper-$(basename "$notice")"
    fi
  done
fi
if [[ -f "$duckdb_library" && -f "$(dirname "$duckdb_library")/LICENSE" ]]; then
  ditto "$(dirname "$duckdb_library")/LICENSE" "$stage_dir/Contents/Resources/licenses/DuckDB-LICENSE"
fi
if [[ -d "$mongoc_config" ]]; then
  mongoc_prefix="$(cd "$mongoc_config/../../.." && pwd)"
  for notice in "$mongoc_prefix"/share/mongo-c-driver/*/{COPYING,THIRD_PARTY_NOTICES}; do
    if [[ -f "$notice" ]]; then
      ditto "$notice" "$stage_dir/Contents/Resources/licenses/Mongo-C-$(basename "$notice")"
    fi
  done
fi
clickhouse_source="$(sed -n 's/^FETCHCONTENT_SOURCE_DIR_QUESAIL_CLICKHOUSE:PATH=//p' "$build_dir/CMakeCache.txt")"
if [[ -z "$clickhouse_source" ]]; then clickhouse_source="$build_dir/_deps/quesail_clickhouse-src"; fi
if [[ -f "$clickhouse_source/LICENSE" ]]; then
  ditto "$clickhouse_source/LICENSE" "$stage_dir/Contents/Resources/licenses/ClickHouse-Cpp-LICENSE"
fi
find "$build_dir" -path '*/odpi-*/LICENSE*' -type f -maxdepth 6 -exec cp {} "$stage_dir/Contents/Resources/licenses/" \;
mysql_client_root="$(sed -n 's/^QUESAIL_MYSQL_CLIENT_ROOT:PATH=//p' "$build_dir/CMakeCache.txt")"
if [[ -n "$mysql_client_root" && -f "$mysql_client_root/LICENSE" ]]; then
  mkdir -p "$stage_dir/Contents/Resources/licenses/mysql-client"
  ditto "$mysql_client_root/LICENSE" "$stage_dir/Contents/Resources/licenses/mysql-client/LICENSE"
  for notice in INFO_BIN INFO_SRC; do
    if [[ -f "$mysql_client_root/$notice" ]]; then ditto "$mysql_client_root/$notice" "$stage_dir/Contents/Resources/licenses/mysql-client/$notice"; fi
  done
fi
if [[ -n "${QUESAIL_MACOS_MARIADB_ROOT:-}" && -f "$QUESAIL_MACOS_MARIADB_ROOT/COPYING.LIB" ]]; then
  ditto "$QUESAIL_MACOS_MARIADB_ROOT/COPYING.LIB" "$stage_dir/Contents/Resources/licenses/libmariadb-COPYING.LIB"
fi
ob_root="$(sed -n 's/^QUESAIL_OCEANBASE_CLIENT_ROOT:PATH=//p' "$build_dir/CMakeCache.txt")"
if [[ -f "$obclient" && -n "$ob_root" ]]; then
  mkdir -p "$stage_dir/Contents/Resources/licenses/oceanbase-client"
  for license_item in COPYING.LIB source-url.txt; do
    if [[ -f "$ob_root/$license_item" ]]; then
      ditto "$ob_root/$license_item" "$stage_dir/Contents/Resources/licenses/oceanbase-client/$license_item"
    fi
  done
fi
go_executable="$(sed -n 's/^QUESAIL_GO_EXECUTABLE:FILEPATH=//p' "$build_dir/CMakeCache.txt")"
install_go_worker() {
  local name="$1" sources="$2" label="$3"
  [[ -x "$go_executable" && -x "$build_dir/$name" ]] || return 0
  local helpers="$stage_dir/Contents/Helpers" licenses="$stage_dir/Contents/Resources/licenses"
  mkdir -p "$helpers" "$licenses"
  ditto "$build_dir/$name" "$helpers/$name"
  local go_root go_license
  go_root="$("$go_executable" env GOROOT)"
  go_license="$go_root/LICENSE"
  if [[ ! -f "$go_license" ]]; then go_license="$(dirname "$go_root")/LICENSE"; fi
  ditto "$go_license" "$licenses/$label-Go-LICENSE"
  (
    cd "$sources"
    GOTOOLCHAIN=local "$go_executable" list -m -f '{{if .Dir}}{{.Path}} {{.Dir}}{{end}}' all |
      while IFS=' ' read -r module root; do
        if [[ "$module" == quesail.local/* || "$module" == quesail/* || -z "$root" ]]; then continue; fi
        local notice module_name="${module//\//-}"
        for notice in LICENSE NOTICE PATENTS; do
          if [[ -f "$root/$notice" ]]; then ditto "$root/$notice" "$licenses/$label-$module_name-$notice"; fi
        done
      done
  )
}
if [[ "$(sed -n 's/^QUESAIL_WITH_NEBULA:BOOL=//p' "$build_dir/CMakeCache.txt")" == ON ]]; then
  install_go_worker quesail-nebula-worker apps/tools/nebula_worker Nebula-Worker
fi
if [[ "$(sed -n 's/^QUESAIL_WITH_SERVICEBUS_AMQP:BOOL=//p' "$build_dir/CMakeCache.txt")" == ON ]]; then
  install_go_worker quesail-servicebus-worker apps/tools/servicebus_worker ServiceBus-Worker
fi
if [[ "$(sed -n 's/^QUESAIL_WITH_MONGO_WORKER:BOOL=//p' "$build_dir/CMakeCache.txt")" == ON ]]; then
  install_go_worker quesail-mongo-worker apps/tools/mongo_worker Mongo-Worker
fi
if [[ "$(sed -n 's/^QUESAIL_WITH_CASSANDRA_WORKER:BOOL=//p' "$build_dir/CMakeCache.txt")" == ON ]]; then
  install_go_worker quesail-cassandra-worker apps/tools/cassandra_worker Cassandra-Worker
fi
if [[ "$(sed -n 's/^QUESAIL_WITH_KAFKA_WORKER:BOOL=//p' "$build_dir/CMakeCache.txt")" == ON ]]; then
  install_go_worker quesail-kafka-worker apps/tools/kafka_worker Kafka-Worker
fi
if [[ "$(sed -n 's/^QUESAIL_WITH_ZOOKEEPER_WORKER:BOOL=//p' "$build_dir/CMakeCache.txt")" == ON ]]; then
  install_go_worker quesail-zookeeper-worker apps/tools/zookeeper_worker ZooKeeper-Worker
fi
if [[ "$(sed -n 's/^QUESAIL_BUNDLE_HIREDIS:BOOL=//p' "$build_dir/CMakeCache.txt")" == ON &&
      "$(sed -n 's/^QUESAIL_WITH_REDIS:BOOL=//p' "$build_dir/CMakeCache.txt")" == ON ]]; then
  redis_source="$build_dir/driver-runtime/redis"
  redis_bundle="$stage_dir/Contents/Frameworks"
  mkdir -p "$redis_bundle"
  ditto "$redis_source/libquesail-hiredis.dylib" "$redis_bundle/libquesail-hiredis.dylib"
  mkdir -p "$stage_dir/Contents/Resources/licenses"
  ditto "$redis_source/COPYING" "$stage_dir/Contents/Resources/licenses/hiredis-COPYING"
  codesign --force --sign - "$redis_bundle/libquesail-hiredis.dylib"
fi
target_arch="$(lipo -archs "$stage_dir/Contents/MacOS/quesail")"
if [[ "$target_arch" == "arm64" || "$target_arch" == "x86_64" ]]; then
  while IFS= read -r -d '' bin_file; do
    file_archs="$(lipo -archs "$bin_file" 2>/dev/null || true)"
    if [[ "$file_archs" == *" "* && " $file_archs " == *" $target_arch "* ]]; then
      file_mode="$(stat -f '%Lp' "$bin_file")"
      lipo -thin "$target_arch" "$bin_file" -output "${bin_file}.thin"
      chmod "$file_mode" "${bin_file}.thin"
      mv -f "${bin_file}.thin" "$bin_file"
    fi
  done < <(find "$stage_dir/Contents/Frameworks" "$stage_dir/Contents/PlugIns" -type f -print0)
fi
for strip_target in "$stage_dir/Contents/MacOS/quesail" "$stage_dir/Contents/MacOS/quesail-cli" \
                    "$stage_dir/Contents/Frameworks"/libquesail_*.dylib; do
  if [[ -f "$strip_target" ]]; then
    strip -x "$strip_target"
  fi
done
codesign --force --deep --sign - "$stage_dir"
codesign --verify --deep --strict "$stage_dir"
if [[ "${QUESAIL_PACKAGE_SMOKE_TEST:-1}" == 1 ]]; then
  "$stage_dir/Contents/MacOS/quesail" --version
  "$stage_dir/Contents/MacOS/quesail" --verify-app-icon
  verify_drivers="sqlite:native,jdbc"
  cache_flag() {
    grep -E "^$1:(BOOL|INTERNAL)=(ON|TRUE|1)$" "$build_dir/CMakeCache.txt" >/dev/null 2>&1
  }
  if cache_flag QUESAIL_SSH_ENABLED; then verify_drivers="$verify_drivers,ssh"; fi
  if cache_flag QUESAIL_MYSQL_ENABLED; then verify_drivers="$verify_drivers,mysql:native"; fi
  if cache_flag QUESAIL_POSTGRES_ENABLED; then verify_drivers="$verify_drivers,postgresql:native"; fi
  if cache_flag QUESAIL_WITH_ORACLE; then verify_drivers="$verify_drivers,oracle:native"; fi
  "$stage_dir/Contents/MacOS/quesail" --verify-drivers "$verify_drivers"
  "$quesail_cli" --version
  if [[ -x "$build_dir/jdbc/runtime/bin/java" ]]; then
    "$build_dir/jdbc/runtime/bin/java" -version
  fi
fi

case "$(lipo -archs "$stage_dir/Contents/MacOS/quesail")" in
  arm64) edition=Arm ;;
  x86_64) edition=Intel ;;
  *) edition=Universal ;;
esac
case "$edition" in
  Arm) python3 scripts/package-driver-components.py "$build_dir" "$package_dir/components" macos-arm64 ;;
  Intel) python3 scripts/package-driver-components.py "$build_dir" "$package_dir/components" macos-x86_64 ;;
esac
artifact="$package_dir/Quesail-$version-macOS-$edition"
ditto -c -k --keepParent "$stage_dir" "$artifact-Portable.zip"
sign_args=()
if [[ -n "${QUESAIL_PKG_SIGN_IDENTITY:-}" ]]; then
  sign_args=(--sign "$QUESAIL_PKG_SIGN_IDENTITY")
fi
productbuild ${sign_args[@]+"${sign_args[@]}"} --component "$stage_dir" /Applications "$artifact-Setup.pkg"
payload="$(pkgutil --payload-files "$artifact-Setup.pkg")"
[[ "$payload" == *Quesail.app/Contents/MacOS/quesail* ]]
