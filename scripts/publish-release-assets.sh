#!/usr/bin/env bash
set -euo pipefail

: "${GH_TOKEN:?GH_TOKEN is required}"
: "${GITHUB_REPOSITORY:?GITHUB_REPOSITORY is required}"
: "${TAG:?TAG is required}"
: "${VERSION:?VERSION is required}"
: "${BASE_VERSION:?BASE_VERSION is required}"
: "${CHANNEL:?CHANNEL is required}"
: "${IS_PRERELEASE:?IS_PRERELEASE is required}"
: "${NOTES_PATH:?NOTES_PATH is required}"
: "${RUN_ID:?RUN_ID is required}"
: "${OSS_DRIVER_CACHE:?OSS_DRIVER_CACHE is required}"

stage="$(mktemp -d)"
trap 'rm -rf -- "$stage"' EXIT
mkdir -p "$stage/download" "$stage/upload"
gh run download "$RUN_ID" --repo "$GITHUB_REPOSITORY" --pattern 'Quesail-*' --dir "$stage/download"

while IFS= read -r -d '' asset; do
  filename="$(basename "$asset")"
  artifact="$(basename "$(dirname "$asset")")"
  case "$filename" in
    "quesail_${BASE_VERSION}_"*.deb)
      case "$artifact" in
        Quesail-ubuntu-x64) filename="Quesail-$BASE_VERSION-Ubuntu-24.04-amd64.deb" ;;
        Quesail-ubuntu-arm64) filename="Quesail-$BASE_VERSION-Ubuntu-24.04-arm64.deb" ;;
        Quesail-debian-x64) filename="Quesail-$BASE_VERSION-Debian-13-amd64.deb" ;;
        Quesail-debian-arm64) filename="Quesail-$BASE_VERSION-Debian-13-arm64.deb" ;;
        Quesail-debian12-x64) filename="Quesail-$BASE_VERSION-Debian-12-amd64.deb" ;;
        Quesail-debian12-arm64) filename="Quesail-$BASE_VERSION-Debian-12-arm64.deb" ;;
        *) continue ;;
      esac ;;
    test-results-*.xml)
      continue ;;
  esac
  if [[ "$filename" == *.sha256 ]]; then
    continue
  fi
  install -m 644 "$asset" "$stage/upload/$filename"
done < <(find "$stage/download" -type f -print0)

shopt -s nullglob
rocky_portables=("$stage/upload/Quesail-${BASE_VERSION}-rocky9-"*"-x86_64-Portable.tar.gz")
universal_linux="$stage/upload/Quesail-${BASE_VERSION}-Linux-x86_64-Portable.tar.gz"
if (( ${#rocky_portables[@]} > 0 )) && [[ ! -e "$universal_linux" ]]; then
  install -m 644 "${rocky_portables[0]}" "$universal_linux"
fi
rocky_arm_portables=("$stage/upload/Quesail-${BASE_VERSION}-rocky9-"*"-aarch64-Portable.tar.gz")
universal_linux_arm="$stage/upload/Quesail-${BASE_VERSION}-Linux-aarch64-Portable.tar.gz"
if (( ${#rocky_arm_portables[@]} > 0 )) && [[ ! -e "$universal_linux_arm" ]]; then
  install -m 644 "${rocky_arm_portables[0]}" "$universal_linux_arm"
fi

python3 scripts/bundle-offline-drivers.py fetch \
  --tier oss \
  --cache-dir "$OSS_DRIVER_CACHE" \
  --out-dir "$stage/oss-drivers" \
  --out-archive "$stage/upload/Quesail-${BASE_VERSION}-Drivers-Offline-OSS.tar.gz"

win11_portable="$stage/upload/Quesail-${BASE_VERSION}-Win11-x64-Portable.zip"
if [[ -f "$win11_portable" ]]; then
  win_args=()
  [[ -f "$stage/upload/Quesail-${BASE_VERSION}-JRE-windows-x86_64.tar.gz" ]] && \
    win_args+=(--jre-tar "$stage/upload/Quesail-${BASE_VERSION}-JRE-windows-x86_64.tar.gz")
  [[ -f "$stage/upload/Quesail-${BASE_VERSION}-Driver-Redis-windows-x86_64.tar.gz" ]] && \
    win_args+=(--redis-tar "$stage/upload/Quesail-${BASE_VERSION}-Driver-Redis-windows-x86_64.tar.gz")
  python3 scripts/bundle-offline-drivers.py assemble-full \
    --platform windows \
    --tier oss \
    --portable "$win11_portable" \
    --drivers-dir "$stage/oss-drivers/components" \
    "${win_args[@]}" \
    --output "$stage/upload/Quesail-${BASE_VERSION}-Win11-x64-Full-OSS-Portable.zip"
fi

win7_portable="$stage/upload/Quesail-${BASE_VERSION}-Win7-x64-Portable.zip"
if [[ -f "$win7_portable" ]]; then
  win7_args=()
  [[ -f "$stage/upload/Quesail-${BASE_VERSION}-JRE-windows7-x86_64.zip" ]] && \
    win7_args+=(--jre-tar "$stage/upload/Quesail-${BASE_VERSION}-JRE-windows7-x86_64.zip")
  [[ -f "$stage/upload/Quesail-${BASE_VERSION}-Driver-Redis-windows7-x86_64.tar.gz" ]] && \
    win7_args+=(--redis-tar "$stage/upload/Quesail-${BASE_VERSION}-Driver-Redis-windows7-x86_64.tar.gz")
  python3 scripts/bundle-offline-drivers.py assemble-full \
    --platform windows \
    --tier oss \
    --portable "$win7_portable" \
    --drivers-dir "$stage/oss-drivers/components" \
    "${win7_args[@]}" \
    --output "$stage/upload/Quesail-${BASE_VERSION}-Win7-x64-Full-OSS-Portable.zip"
fi

if [[ -f "$universal_linux" ]]; then
  linux_args=()
  [[ -f "$stage/upload/Quesail-${BASE_VERSION}-JRE-linux-x86_64.tar.gz" ]] && \
    linux_args+=(--jre-tar "$stage/upload/Quesail-${BASE_VERSION}-JRE-linux-x86_64.tar.gz")
  [[ -f "$stage/upload/Quesail-${BASE_VERSION}-Driver-Redis-linux-x86_64.tar.gz" ]] && \
    linux_args+=(--redis-tar "$stage/upload/Quesail-${BASE_VERSION}-Driver-Redis-linux-x86_64.tar.gz")
  python3 scripts/bundle-offline-drivers.py assemble-full \
    --platform linux \
    --tier oss \
    --portable "$universal_linux" \
    --drivers-dir "$stage/oss-drivers/components" \
    "${linux_args[@]}" \
    --output "$stage/upload/Quesail-${BASE_VERSION}-Linux-x86_64-Full-OSS-Portable.tar.gz"
fi

if [[ -f "$universal_linux_arm" ]]; then
  linux_arm_args=()
  [[ -f "$stage/upload/Quesail-${BASE_VERSION}-JRE-linux-arm64.tar.gz" ]] && \
    linux_arm_args+=(--jre-tar "$stage/upload/Quesail-${BASE_VERSION}-JRE-linux-arm64.tar.gz")
  [[ -f "$stage/upload/Quesail-${BASE_VERSION}-Driver-Redis-linux-arm64.tar.gz" ]] && \
    linux_arm_args+=(--redis-tar "$stage/upload/Quesail-${BASE_VERSION}-Driver-Redis-linux-arm64.tar.gz")
  python3 scripts/bundle-offline-drivers.py assemble-full \
    --platform linux \
    --tier oss \
    --portable "$universal_linux_arm" \
    --drivers-dir "$stage/oss-drivers/components" \
    "${linux_arm_args[@]}" \
    --output "$stage/upload/Quesail-${BASE_VERSION}-Linux-aarch64-Full-OSS-Portable.tar.gz"
fi

glibc231_x64_portable="$stage/upload/Quesail-${BASE_VERSION}-Linux-glibc231-x86_64-Portable.tar.gz"
if [[ -f "$glibc231_x64_portable" ]]; then
  g231_x64_args=()
  [[ -f "$stage/upload/Quesail-${BASE_VERSION}-JRE-linux-x86_64.tar.gz" ]] && \
    g231_x64_args+=(--jre-tar "$stage/upload/Quesail-${BASE_VERSION}-JRE-linux-x86_64.tar.gz")
  [[ -f "$stage/upload/Quesail-${BASE_VERSION}-Driver-Redis-linux-glibc231-x86_64.tar.gz" ]] && \
    g231_x64_args+=(--redis-tar "$stage/upload/Quesail-${BASE_VERSION}-Driver-Redis-linux-glibc231-x86_64.tar.gz")
  python3 scripts/bundle-offline-drivers.py assemble-full \
    --platform linux \
    --tier oss \
    --portable "$glibc231_x64_portable" \
    --drivers-dir "$stage/oss-drivers/components" \
    "${g231_x64_args[@]}" \
    --output "$stage/upload/Quesail-${BASE_VERSION}-Linux-glibc231-x86_64-Full-OSS-Portable.tar.gz"
fi

glibc231_arm_portable="$stage/upload/Quesail-${BASE_VERSION}-Linux-glibc231-aarch64-Portable.tar.gz"
if [[ -f "$glibc231_arm_portable" ]]; then
  g231_arm_args=()
  [[ -f "$stage/upload/Quesail-${BASE_VERSION}-JRE-linux-arm64.tar.gz" ]] && \
    g231_arm_args+=(--jre-tar "$stage/upload/Quesail-${BASE_VERSION}-JRE-linux-arm64.tar.gz")
  [[ -f "$stage/upload/Quesail-${BASE_VERSION}-Driver-Redis-linux-glibc231-arm64.tar.gz" ]] && \
    g231_arm_args+=(--redis-tar "$stage/upload/Quesail-${BASE_VERSION}-Driver-Redis-linux-glibc231-arm64.tar.gz")
  python3 scripts/bundle-offline-drivers.py assemble-full \
    --platform linux \
    --tier oss \
    --portable "$glibc231_arm_portable" \
    --drivers-dir "$stage/oss-drivers/components" \
    "${g231_arm_args[@]}" \
    --output "$stage/upload/Quesail-${BASE_VERSION}-Linux-glibc231-aarch64-Full-OSS-Portable.tar.gz"
fi

for pair in \
  "Linux-glibc231-amd64.deb:Kylin-V10-SP1-amd64.deb" \
  "Linux-glibc231-arm64.deb:Kylin-V10-SP1-arm64.deb" \
  "Linux-glibc231-x86_64-Portable.tar.gz:Kylin-V10-SP1-x86_64-Portable.tar.gz" \
  "Linux-glibc231-aarch64-Portable.tar.gz:Kylin-V10-SP1-aarch64-Portable.tar.gz" \
  "Linux-glibc231-x86_64-Full-OSS-Portable.tar.gz:Kylin-V10-SP1-x86_64-Full-OSS-Portable.tar.gz" \
  "Linux-glibc231-aarch64-Full-OSS-Portable.tar.gz:Kylin-V10-SP1-aarch64-Full-OSS-Portable.tar.gz"; do
  src_name="Quesail-${BASE_VERSION}-${pair%%:*}"
  dst_name="Quesail-${BASE_VERSION}-${pair#*:}"
  if [[ -f "$stage/upload/$src_name" && ! -e "$stage/upload/$dst_name" ]]; then
    install -m 644 "$stage/upload/$src_name" "$stage/upload/$dst_name"
  fi
done

python3 scripts/generate-release-manifest.py \
  --dir "$stage/upload" \
  --version "$VERSION" \
  --asset-version "$BASE_VERSION" \
  --channel "$CHANNEL" \
  --repo "$GITHUB_REPOSITORY" \
  --tag "$TAG" \
  --notes "$NOTES_PATH" \
  --write-release-notes "$stage/release-notes.md"

if ls "$stage/upload"/Quesail-*-Worker-* >/dev/null 2>&1; then
  python3 scripts/update-components-manifest.py \
    --archives-dir "$stage/upload" \
    --repo "$GITHUB_REPOSITORY" \
    --tag "$TAG" \
    --output "$stage/upload/components-manifest.json" || true
fi

mkdir -p "$stage/aliases"
python3 scripts/create-release-aliases.py --src-dir "$stage/upload" --out-dir "$stage/aliases"

shopt -s nullglob
upload_files=("$stage/upload/"* "$stage/aliases/"*)
shopt -u nullglob

prerelease_flag=()
if [[ "$IS_PRERELEASE" == "true" ]]; then
  prerelease_flag=(--prerelease)
fi

if gh release view "$TAG" --repo "$GITHUB_REPOSITORY" >/dev/null 2>&1; then
  gh release upload "$TAG" "${upload_files[@]}" --clobber --repo "$GITHUB_REPOSITORY"
  gh release edit "$TAG" --notes-file "$stage/release-notes.md" "${prerelease_flag[@]}" --repo "$GITHUB_REPOSITORY"
else
  gh release create "$TAG" "${upload_files[@]}" \
    --title "Quesail $VERSION" \
    --notes-file "$stage/release-notes.md" \
    "${prerelease_flag[@]}" \
    --repo "$GITHUB_REPOSITORY"
fi
