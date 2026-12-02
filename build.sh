#!/bin/bash
# Build ZMK firmware for CIDOO V75 Plus (Telink TLSR9511B / B91) on macOS / Linux
#
# Usage: ./build.sh [-p] [-v] [-m] [-c] [-o] [-b] [-a] [--blob | --privacy] [--test-image]
#   -p  pristine build
#   -v  verbose output
#   -m  build MCUboot bootloader
#   -c  create combined flash image (MCUboot + signed app)
#   -o  create OTA-ready image (combined + Telink header + CRC32)
#   -b  build monolithic OTA bridge (for stock-to-ZMK USB install)
#   -a  all: MCUboot + app + combined + OTA + bridge
#   --blob        use Telink proprietary BLE controller blob (default: openll)
#   --privacy     enable BT_PRIVACY (openll only)
#   --test-image  build unconfirmed test image (auto-reverts on reset)

set -euo pipefail
cd "$(dirname "$0")"

source .venv/bin/activate
export ZEPHYR_BASE="$(pwd)/zephyr"
export ZEPHYR_SDK_INSTALL_DIR="$(pwd)/toolchain/zephyr-sdk-0.17.0"
export ZEPHYR_TOOLCHAIN_VARIANT="zephyr"

BOARD="cidoo_v75plus"
PRISTINE=""
VERBOSE_CMAKE=""
BUILD_MCUBOOT=0
BUILD_COMBINED=0
BUILD_OTA=0
BUILD_BRIDGE=0
BUILD_APP=1
APP_CONF="$(pwd)/conf/app.conf"
USE_BLOB=0
USE_PRIVACY=0
USE_TEST_IMAGE=0
BUILD_DIR="${BUILD_DIR:-build}"

PATCH_YML="zmk/zephyr/patches.yml"

patch_yml() {
    python3 - "$PATCH_YML" "$@" <<'PYEOF'
import sys, yaml
yml, cmd, args = sys.argv[1], sys.argv[2], sys.argv[3:]
data = yaml.safe_load(open(yml))
patches = data.get("patches") or []
if cmd == "modules":
    print("\n".join(dict.fromkeys(p["module"] for p in patches)))
elif cmd == "paths":
    print("\n".join(p["path"] for p in patches if p["module"] == args[0]))
elif cmd == "subset":
    keep = set(args[1:])
    data["patches"] = [p for p in patches if p["path"] in keep]
    yaml.safe_dump(data, open(args[0], "w"), sort_keys=False)
PYEOF
}

patch_id_of() {
    git patch-id --stable < "$1" | awk '{print $1}'
}

apply_patches() {
    local missing=()
    local mod path subj commit pid_file pid_commit
    while IFS= read -r mod; do
        [ -z "$mod" ] && continue
        [ -d "$mod" ] || continue
        local seen_missing=0
        while IFS= read -r path; do
            [ -z "$path" ] && continue
            subj=$(sed -n 's/^Subject: \(\[PATCH[^]]*\] \)\{0,1\}//p' "patches/$path" | head -n 1)
            commit=$(git -C "$mod" log --fixed-strings --grep="$subj" --format='%H' -n 1 manifest-rev..HEAD 2>/dev/null || true)
            if [ -n "$commit" ]; then
                if [ "$seen_missing" -eq 1 ]; then
                    echo "ERROR: Patch gap in $mod at $path. Reset tree with: git -C $mod checkout --detach manifest-rev" >&2
                    exit 1
                fi
                pid_file=$(patch_id_of "patches/$path")
                pid_commit=$(git -C "$mod" show "$commit" | git patch-id --stable | awk '{print $1}')
                if [ "$pid_file" != "$pid_commit" ]; then
                    echo "ERROR: Applied patch mismatch in $mod for $path" >&2
                    exit 1
                fi
            else
                seen_missing=1
                missing+=("$path")
            fi
        done < <(patch_yml paths "$mod")
    done < <(patch_yml modules)

    if [ "${#missing[@]}" -gt 0 ]; then
        echo "=== Applying ${#missing[@]} upstream patch(es) ==="
        local tmp_yml
        tmp_yml=$(mktemp)
        trap 'rm -f "$tmp_yml"' RETURN
        patch_yml subset "$tmp_yml" "${missing[@]}"
        west patch -b "$(pwd)/patches" -l "$tmp_yml" apply
    fi
}

while [[ $# -gt 0 ]]; do
    case "$1" in
        -p) PRISTINE="-p always" ;;
        -v) VERBOSE_CMAKE="-v" ;;
        -m) BUILD_MCUBOOT=1 ;;
        -c) BUILD_COMBINED=1 ;;
        -o) BUILD_OTA=1; BUILD_COMBINED=1 ;;
        -b) BUILD_BRIDGE=1; BUILD_APP=0 ;;
        -a) BUILD_MCUBOOT=1; BUILD_APP=1; BUILD_COMBINED=1; BUILD_OTA=1; BUILD_BRIDGE=1 ;;
        -pa|-ap) PRISTINE="-p always"; BUILD_MCUBOOT=1; BUILD_APP=1; BUILD_COMBINED=1; BUILD_OTA=1; BUILD_BRIDGE=1 ;;
        --blob) USE_BLOB=1 ;;
        --openll) USE_BLOB=0 ;;
        --privacy) USE_PRIVACY=1 ;;
        --test-image) USE_TEST_IMAGE=1 ;;
        *) echo "Unknown arg: $1" >&2; exit 1 ;;
    esac
    shift
done

if [ "$USE_BLOB" -eq 1 ] && [ "$USE_PRIVACY" -eq 1 ]; then
    echo "ERROR: --privacy is only supported with openll (not --blob)" >&2
    exit 1
fi

apply_patches

# ── 1. MCUboot ───────────────────────────────────────────────
if [ "$BUILD_MCUBOOT" -eq 1 ]; then
    echo "=== Building MCUboot for $BOARD ==="
    west build $PRISTINE $VERBOSE_CMAKE -d build-mcuboot -b "$BOARD" bootloader/mcuboot/boot/zephyr -- \
        -DEXTRA_CONF_FILE="$(pwd)/conf/mcuboot.conf" \
        -DEXTRA_DTC_OVERLAY_FILE="$(pwd)/conf/mcuboot.overlay" \
        -DDTS_ROOT="$(pwd)/zmk;$(pwd)/zmk-src/app" \
        -DZMK_EXTRA_MODULES="$(pwd)/zmk;$(pwd)/zmk-src/app"

    SIZE=$(wc -c < build-mcuboot/zephyr/zephyr.bin | tr -d ' ')
    echo "MCUboot binary: $SIZE bytes (max 65536)"
    if [ "$SIZE" -gt 65536 ]; then
        echo "ERROR: MCUboot exceeds 64KB boot partition!" >&2
        exit 1
    fi
fi

# ── 2. ZMK Application ───────────────────────────────────────
if [ "$BUILD_APP" -eq 1 ]; then
    EXTRA_CONFS="$APP_CONF"
    if [ "$USE_BLOB" -eq 1 ]; then
        [ -f zmk/lib/liblt_9518_zephyr.a ] || ./fetch_ble_blob.sh
        EXTRA_CONFS="$EXTRA_CONFS;$(pwd)/conf/blob.conf"
    else
        EXTRA_CONFS="$EXTRA_CONFS;$(pwd)/conf/openll.conf"
    fi
    if [ "$USE_PRIVACY" -eq 1 ]; then
        EXTRA_CONFS="$EXTRA_CONFS;$(pwd)/conf/privacy.conf"
    fi
    if [ "$USE_TEST_IMAGE" -eq 1 ]; then
        EXTRA_CONFS="$EXTRA_CONFS;$(pwd)/conf/test-image.conf"
    fi

    echo "=== Building ZMK app for $BOARD (openll=$((1 - USE_BLOB))) ==="
    west build $PRISTINE $VERBOSE_CMAKE -d "$BUILD_DIR" -b "$BOARD" zmk-src/app -- \
        -DZMK_CONFIG="$(pwd)/zmk/boards/$BOARD" \
        -DZMK_EXTRA_MODULES="$(pwd)/zmk" \
        -DEXTRA_CONF_FILE="$EXTRA_CONFS" \
        -DEXTRA_DTC_OVERLAY_FILE="$(pwd)/zmk/boards/$BOARD/$BOARD.keymap;$(pwd)/conf/mcumgr.overlay;$(pwd)/conf/studio-usb.overlay"
fi

# ── 3. Combined Flash Image (MCUboot @ 0x0 + signed app @ 0x10000) ───────────
if [ "$BUILD_COMBINED" -eq 1 ]; then
    echo "=== Creating combined flash image ($BUILD_DIR/combined.bin) ==="
    python3 - "build-mcuboot/zephyr/zephyr.bin" "$BUILD_DIR/zephyr/zmk.signed.bin" "$BUILD_DIR/combined.bin" <<'PYEOF'
import sys
mcuboot = open(sys.argv[1], "rb").read()
app = open(sys.argv[2], "rb").read()
assert len(mcuboot) <= 0x10000, f"MCUboot too large: {len(mcuboot)} > 65536"
out = bytearray(b"\xFF" * (0x10000 + len(app)))
out[:len(mcuboot)] = mcuboot
out[0x10000:0x10000 + len(app)] = app
open(sys.argv[3], "wb").write(out)
print(f"Wrote {sys.argv[3]} ({len(out):,} bytes: MCUboot={len(mcuboot):,}B + App={len(app):,}B)")
PYEOF
    if [ "$BUILD_OTA" -eq 1 ]; then
        python3 tools/prepare_ota.py "$BUILD_DIR/combined.bin" -o "$BUILD_DIR/combined_ota.bin"
    fi
fi

# ── 4. Monolithic OTA Bridge (stock -> ZMK USB install) ──────────────────────
if [ "$BUILD_BRIDGE" -eq 1 ]; then
    echo "=== Building monolithic OTA bridge for $BOARD ==="
    west build $PRISTINE $VERBOSE_CMAKE -d build-bridge -b "$BOARD" zmk-src/app -- \
        -DZMK_CONFIG="$(pwd)/zmk/boards/$BOARD" \
        -DZMK_EXTRA_MODULES="$(pwd)/zmk" \
        -DEXTRA_CONF_FILE="$(pwd)/conf/ota-bridge.conf" \
        -DEXTRA_DTC_OVERLAY_FILE="$(pwd)/zmk/boards/$BOARD/$BOARD.keymap;$(pwd)/conf/mcumgr.overlay"

    SIZE=$(wc -c < build-bridge/zephyr/zmk.bin | tr -d ' ')
    echo "Bridge binary: $SIZE bytes (max 262144 for bank 1)"
    if [ "$SIZE" -gt 262144 ]; then
        echo "ERROR: Bridge exceeds 256KB!" >&2
        exit 1
    fi
    python3 tools/prepare_ota.py build-bridge/zephyr/zmk.bin -o build-bridge/bridge_ota.bin
fi

echo "=== Build complete ==="
