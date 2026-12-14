#!/usr/bin/env bash
set -euo pipefail

if [[ $# -ne 2 ]]; then
    echo "usage: $0 <android-sdk-root> <output-directory>" >&2
    exit 2
fi

sdk_root=$(cd "$1" && pwd)
out_dir=$2
script_dir=$(cd "$(dirname "$0")" && pwd)
platform="$sdk_root/platforms/android-35/android.jar"
build_tools="$sdk_root/build-tools/35.0.1"

for tool in javac zip keytool; do
    command -v "$tool" >/dev/null || { echo "required tool not found: $tool" >&2; exit 1; }
done
for tool in aapt2 d8 zipalign apksigner; do
    [[ -x "$build_tools/$tool" ]] || { echo "Android build tool not found: $build_tools/$tool" >&2; exit 1; }
done
[[ -f "$platform" ]] || { echo "Android platform not found: $platform" >&2; exit 1; }

rm -rf "$out_dir"
mkdir -p "$out_dir/classes" "$out_dir/dex"
javac -source 8 -target 8 -bootclasspath "$platform" \
    -d "$out_dir/classes" "$script_dir/CameraProbeActivity.java"

mapfile -d '' class_files < <(find "$out_dir/classes" -type f -name '*.class' -print0)
if [[ ${#class_files[@]} -eq 0 ]]; then
    echo "Camera probe compilation produced no class files" >&2
    exit 1
fi
"$build_tools/d8" --release --min-api 23 --lib "$platform" \
    --output "$out_dir/dex" "${class_files[@]}"

"$build_tools/aapt2" link \
    -I "$platform" \
    --manifest "$script_dir/AndroidManifest.xml" \
    --min-sdk-version 23 \
    --target-sdk-version 32 \
    --version-code 1 \
    --version-name 1.0 \
    -o "$out_dir/probe-unsigned.apk"

(cd "$out_dir/dex" && zip -q "$out_dir/probe-unsigned.apk" classes.dex)
"$build_tools/zipalign" -f -p 4 "$out_dir/probe-unsigned.apk" "$out_dir/probe-aligned.apk"
keytool -genkeypair -noprompt -keystore "$out_dir/probe.keystore" \
    -storepass qtscrcpy-test -keypass qtscrcpy-test -alias camera-probe \
    -keyalg RSA -keysize 2048 -validity 3650 \
    -dname "CN=QtScrcpy Camera E2E Probe"
"$build_tools/apksigner" sign \
    --ks "$out_dir/probe.keystore" \
    --ks-pass pass:qtscrcpy-test \
    --key-pass pass:qtscrcpy-test \
    --out "$out_dir/QtScrcpyCameraProbe.apk" \
    "$out_dir/probe-aligned.apk"
"$build_tools/apksigner" verify --verbose "$out_dir/QtScrcpyCameraProbe.apk"
