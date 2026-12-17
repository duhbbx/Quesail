#!/usr/bin/env bash
set -euo pipefail

if [[ $# -ne 3 ]]; then
  echo "Usage: $0 <arm_artifact_dir> <intel_artifact_dir> <output_dir>" >&2
  exit 2
fi

arm_dir="$1"
intel_dir="$2"
out_dir="$3"

shopt -s nullglob
arm_zips=("$arm_dir"/Quesail-*-macOS-Arm-Portable.zip)
intel_zips=("$intel_dir"/Quesail-*-macOS-Intel-Portable.zip)
shopt -u nullglob

if [[ ${#arm_zips[@]} -ne 1 ]]; then
  echo "Expected exactly 1 Arm zip in $arm_dir, found ${#arm_zips[@]}" >&2
  exit 1
fi
if [[ ${#intel_zips[@]} -ne 1 ]]; then
  echo "Expected exactly 1 Intel zip in $intel_dir, found ${#intel_zips[@]}" >&2
  exit 1
fi

arm_zip="${arm_zips[0]}"
intel_zip="${intel_zips[0]}"
ver="${arm_zip##*/Quesail-}"
ver="${ver%-macOS-Arm-Portable.zip}"

tmp_dir="$(mktemp -d "${TMPDIR:-/tmp}/quesail-universal.XXXXXX")"
trap 'rm -rf -- "$tmp_dir"' EXIT

mkdir -p "$tmp_dir/arm" "$tmp_dir/intel" "$tmp_dir/universal" "$out_dir"
ditto -x -k "$arm_zip" "$tmp_dir/arm"
ditto -x -k "$intel_zip" "$tmp_dir/intel"

arm_app="$tmp_dir/arm/Quesail.app"
intel_app="$tmp_dir/intel/Quesail.app"
out_app="$tmp_dir/universal/Quesail.app"

if [[ ! -d "$arm_app" || ! -d "$intel_app" ]]; then
  echo "Missing Quesail.app in extracted artifacts" >&2
  exit 1
fi

ditto "$arm_app" "$out_app"

merged_count=0
while IFS= read -r -d '' arm_file; do
  rel="${arm_file#$arm_app/}"
  out_file="$out_app/$rel"
  intel_file="$intel_app/$rel"
  if ! file -b "$arm_file" | grep -q "Mach-O"; then
    continue
  fi
  arm_archs="$(lipo -archs "$arm_file" 2>/dev/null || true)"
  if [[ "$arm_archs" == *arm64* && "$arm_archs" == *x86_64* ]]; then
    continue
  fi
  if [[ -f "$intel_file" ]] && file -b "$intel_file" | grep -q "Mach-O"; then
    intel_archs="$(lipo -archs "$intel_file" 2>/dev/null || true)"
    if [[ "$arm_archs" != "$intel_archs" ]] &&
       lipo -info "$arm_file" 2>/dev/null | grep -q "Non-fat" &&
       lipo -info "$intel_file" 2>/dev/null | grep -q "Non-fat"; then
      tmp_merged="$tmp_dir/merged.bin"
      lipo -create "$arm_file" "$intel_file" -output "$tmp_merged"
      cat "$tmp_merged" > "$out_file"
      rm -f -- "$tmp_merged"
      merged_count=$((merged_count + 1))
    fi
  fi
done < <(find "$arm_app" -type f -print0)

# Copy any architecture-specific libraries/plugins/licenses that only exist on Intel.
for subdir in Contents/Frameworks Contents/PlugIns Contents/Resources/licenses; do
  if [[ -d "$intel_app/$subdir" ]]; then
    while IFS= read -r -d '' intel_item; do
      rel="${intel_item#$intel_app/}"
      if [[ ! -e "$out_app/$rel" && ! -L "$out_app/$rel" ]]; then
        mkdir -p "$(dirname "$out_app/$rel")"
        if [[ -L "$intel_item" ]]; then
          cp -P "$intel_item" "$out_app/$rel"
        else
          ditto "$intel_item" "$out_app/$rel"
        fi
      fi
    done < <(find "$intel_app/$subdir" \( -type f -o -type l \) -print0)
  fi
done

echo "Merged $merged_count Mach-O binaries into Universal bundle ($ver)"

codesign --force --deep --sign - "$out_app"
codesign --verify --deep --strict "$out_app"

lipo "$out_app/Contents/MacOS/quesail" -verify_arch arm64 x86_64
lipo "$out_app/Contents/MacOS/quesail-cli" -verify_arch arm64 x86_64

leak_found=0
while IFS= read -r -d '' out_file; do
  if file -b "$out_file" | grep -q "Mach-O"; then
    leaks="$(otool -arch all -L "$out_file" 2>/dev/null | grep -E '/opt/homebrew/|/usr/local/' || true)"
    if [[ -n "$leaks" ]]; then
      echo "Found non-relocated library reference in $out_file:" >&2
      echo "$leaks" >&2
      leak_found=1
    fi
  fi
done < <(find "$out_app" -type f -print0)
if [[ "$leak_found" -ne 0 ]]; then
  exit 1
fi

"$out_app/Contents/MacOS/quesail" --version
"$out_app/Contents/MacOS/quesail" --verify-app-icon
"$out_app/Contents/MacOS/quesail" --verify-drivers sqlite:native,ssh,mysql:native,postgresql:native,oracle:native,jdbc
"$out_app/Contents/MacOS/quesail-cli" --version
if arch -x86_64 /usr/bin/true >/dev/null 2>&1; then
  arch -x86_64 "$out_app/Contents/MacOS/quesail" --verify-app-icon
  arch -x86_64 "$out_app/Contents/MacOS/quesail" --verify-drivers sqlite:native,ssh,mysql:native,postgresql:native,oracle:native,jdbc
fi

artifact="$out_dir/Quesail-$ver-macOS-Universal"
ditto -c -k --keepParent "$out_app" "$artifact-Portable.zip"
sign_args=()
if [[ -n "${QUESAIL_PKG_SIGN_IDENTITY:-}" ]]; then
  sign_args=(--sign "$QUESAIL_PKG_SIGN_IDENTITY")
fi
productbuild ${sign_args[@]+"${sign_args[@]}"} --component "$out_app" /Applications "$artifact-Setup.pkg"
payload="$(pkgutil --payload-files "$artifact-Setup.pkg")"
[[ "$payload" == *Quesail.app/Contents/MacOS/quesail* ]]

(
  cd "$out_dir"
  shasum -a 256 "Quesail-$ver-macOS-Universal-Portable.zip" > "Quesail-$ver-macOS-Universal-Portable.zip.sha256"
  shasum -a 256 "Quesail-$ver-macOS-Universal-Setup.pkg" > "Quesail-$ver-macOS-Universal-Setup.pkg.sha256"
)
