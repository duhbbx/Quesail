#!/usr/bin/env bash
set -euo pipefail
root="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)"
target="${1:?Usage: build-linux.sh ubuntu|debian|debian12|archlinux|fedora|rocky9|glibc231|uos|kylin}"
. /etc/os-release
rpm_distro=""
case "$target:$ID" in
  ubuntu:ubuntu|debian:debian|debian12:debian) generator=DEB ;;
  glibc231:debian) generator=PORTABLE_DEB ;;
  archlinux:arch) generator=ARCH ;;
  fedora:fedora) generator=RPM; rpm_distro=Fedora ;;
  rocky9:rocky) generator=RPM; rpm_distro=RockyLinux ;;
  uos:uos|uos:uniontech|kylin:kylin|kylin:kylinlinux|kylin:openkylin|kylin:neokylin)
    if command -v dpkg-shlibdeps >/dev/null; then generator=DEB
    elif command -v rpmbuild >/dev/null; then generator=RPM
    else echo 'Install dpkg-dev or the RPM build tools on the target runner.' >&2; exit 2
    fi ;;

  *) echo "The $target build must run on its target distribution (found $ID)." >&2; exit 2 ;;
esac
shift
version_tag="${VERSION_ID:-rolling}"
arch="$(uname -m)"
build_dir="${QUESAIL_BUILD_DIR:-$root/build-$target}"
package_dir="${QUESAIL_PACKAGE_DIR:-$root/dist/$target}"
mkdir -p "$package_dir"
cmake -S "$root" -B "$build_dir" -G Ninja -DCMAKE_BUILD_TYPE=Release "$@"
echo "Quesail native Linux driver capabilities:"
grep -E "^(LIBSSH2_FOUND|PostgreSQL_FOUND|MYSQL_FOUND|QUESAIL_MYSQL_HAS_NONBLOCKING|QUESAIL_MYSQL_HAS_SSL_MODE|QUESAIL_MYSQL_HAS_SNI)" "$build_dir/CMakeCache.txt" || true
if grep -qE "^MYSQL_FOUND:INTERNAL=$|^MYSQL_FOUND:INTERNAL=0$" "$build_dir/CMakeCache.txt" && ! grep -q "^MYSQL_FOUND:INTERNAL=1" "$build_dir/CMakeCache.txt"; then
  echo "WARNING: Native MySQL/MariaDB client library not found; install libmysqlclient-dev or libmariadb-dev" >&2
fi
if grep -q "^LIBSSH2_FOUND:INTERNAL=$" "$build_dir/CMakeCache.txt" && ! grep -q "^QUESAIL_SSH2_LIB:FILEPATH=/" "$build_dir/CMakeCache.txt"; then
  echo "WARNING: libssh2 not found; SSH tunnels and SSH test connections disabled (install libssh2-1-dev)" >&2
fi
cmake --build "$build_dir" --parallel "${QUESAIL_JOBS:-4}"
QT_QPA_PLATFORM=offscreen "$build_dir/quesail" --version
if grep -q '^BUILD_TESTING:BOOL=ON$' "$build_dir/CMakeCache.txt"; then
  ctest_rc=0
  QT_QPA_PLATFORM=offscreen ctest --test-dir "$build_dir" --parallel "${QUESAIL_JOBS:-4}" --output-on-failure --output-junit "$build_dir/test-results.xml" || ctest_rc=$?
  cp "$build_dir/test-results.xml" "$package_dir/test-results-$target-$arch.xml" || true
  if [[ "$ctest_rc" -ne 0 ]] && command -v gdb >/dev/null 2>&1 && [[ -f "$build_dir/Testing/Temporary/LastTestsFailed.log" ]]; then
    QT_QPA_PLATFORM=offscreen python3 - "$build_dir" <<'PY' || true
import json, os, subprocess, sys
build_dir = sys.argv[1]
failed = []
with open(os.path.join(build_dir, "Testing/Temporary/LastTestsFailed.log"), "r", encoding="utf-8") as fh:
    for line in fh:
        line = line.strip()
        if ":" in line:
            failed.append(line.split(":", 1)[1])
meta = json.loads(subprocess.check_output(["ctest", "--test-dir", build_dir, "--show-only=json-v1"], text=True))
by_name = {t["name"]: t for t in meta.get("tests", [])}
for name in failed[:5]:
    t = by_name.get(name)
    if not t or not t.get("command"):
        continue
    cwd = None
    for prop in t.get("properties", []):
        if prop.get("name") == "WORKING_DIRECTORY":
            cwd = prop.get("value")
    print(f"\n=== GDB backtrace for failed test: {name} ===", flush=True)
    cmd = ["gdb", "-batch", "-ex", "set pagination off", "-ex", "run", "-ex", "bt 40", "--args"] + t["command"]
    try:
        subprocess.run(cmd, cwd=cwd, timeout=90, check=False)
    except subprocess.TimeoutExpired:
        print(f"=== GDB timed out for {name} ===", flush=True)
PY
  fi
  if [[ "$ctest_rc" -ne 0 ]]; then
    exit "$ctest_rc"
  fi
fi
version="$(sed -n 's/^CMAKE_PROJECT_VERSION:STATIC=//p' "$build_dir/CMakeCache.txt")"
if [[ "$target" == ubuntu && "$arch" == x86_64 ]]; then
  python3 "$root/scripts/package-driver-components.py" "$build_dir" "$package_dir/components" linux-x86_64
elif [[ "$target" == ubuntu && "$arch" == aarch64 ]]; then
  python3 "$root/scripts/package-driver-components.py" "$build_dir" "$package_dir/components" linux-arm64
fi
label="$version-${target%12}-$version_tag-$arch"
if [[ "$target" == glibc231 ]]; then
  label="$version-Linux-glibc231-$arch"
  if [[ -f "$build_dir/driver-runtime/redis/libquesail-hiredis.so" && -f "$build_dir/driver-runtime/redis/COPYING" ]]; then
    mkdir -p "$package_dir/components"
    comp_arch="$arch"
    if [[ "$arch" == aarch64 ]]; then comp_arch=arm64; fi
    redis_pkg="$package_dir/components/Quesail-$version-Driver-Redis-linux-glibc231-$comp_arch.tar.gz"
    tar -czf "$redis_pkg" -C "$build_dir/driver-runtime/redis" libquesail-hiredis.so COPYING
    (cd "$package_dir/components" && sha256sum "$(basename "$redis_pkg")" > "$(basename "$redis_pkg").sha256")
  fi
fi
if [[ "${QUESAIL_RELEASE_BUILD:-false}" == true ]]; then
  case "$target" in
    uos) family=UOS ;;
    kylin) family=Kylin ;;
    *) echo "Unsupported vendor release target: $target" >&2; exit 2 ;;
  esac
  [[ "$version" =~ ^[0-9]+\.[0-9]+\.[0-9]+$ && "$version_tag" =~ ^[[:alnum:]._-]+$ && "$arch" =~ ^[[:alnum:]_]+$ ]]
  label="$version-$family-$ID-$version_tag-$arch"
fi
python3 "$root/scripts/package-linux.py" portable "$build_dir" "$package_dir" "$label"
if [[ "${QUESAIL_RELEASE_BUILD:-false}" == true ]]; then
  case "$generator" in
    DEB) extension=deb; name_var=CPACK_DEBIAN_FILE_NAME ;;
    RPM) extension=rpm; name_var=CPACK_RPM_FILE_NAME ;;
  esac
  installer="Quesail-$label.$extension"
  cpack --config "$build_dir/CPackConfig.cmake" -G "$generator" -B "$package_dir" \
    -D "$name_var=$installer"
  test -s "$package_dir/$installer"
  if [[ "$generator" == DEB ]]; then
    [[ "$(dpkg-deb -f "$package_dir/$installer" Version)" == "$version" ]]
  else
    [[ "$(rpm -qp --queryformat '%{VERSION}' "$package_dir/$installer")" == "$version" ]]
  fi
elif [[ "$generator" == PORTABLE_DEB ]]; then
  deb_arch="$arch"
  if [[ "$arch" == aarch64 ]]; then deb_arch=arm64
  elif [[ "$arch" == x86_64 ]]; then deb_arch=amd64
  fi
  python3 "$root/scripts/package-linux.py" portable-deb "$build_dir" "$package_dir" "$version" \
    --deb-name "Quesail-$version-Linux-glibc231-$deb_arch.deb" --min-glibc 2.31
elif [[ "$generator" == ARCH ]]; then
  python3 "$root/scripts/package-linux.py" arch "$build_dir" "$package_dir" "$version"
elif [[ -n "$rpm_distro" ]]; then
  installer="Quesail-$version-$rpm_distro-$version_tag-$arch.rpm"
  cpack --config "$build_dir/CPackConfig.cmake" -G RPM -B "$package_dir" \
    -D "CPACK_RPM_FILE_NAME=$installer" \
    -D "CPACK_RPM_PACKAGE_REQUIRES=qt6-qtbase-gui"
  [[ "$(rpm -qp --queryformat '%{VERSION} %{ARCH}' "$package_dir/$installer")" == "$version $arch" ]]
else
  cpack --config "$build_dir/CPackConfig.cmake" -G "$generator" -B "$package_dir" \
    -D "CPACK_SYSTEM_NAME=$target-$version_tag-$arch"
fi
