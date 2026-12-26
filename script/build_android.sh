#!/bin/bash
set -e

# Android AAR of core/mobile via the sagernet gomobile fork (gomobile + gobind on PATH, JDK 17,
# ANDROID_HOME/ANDROID_NDK_HOME set). No protoc step: core/mobile does not import gen.
source "$(dirname "$0")/go_core.sh"
TAGS="$CORE_ANDROID_TAGS"
DEST=${DEST:-$PWD/deployment/android}

mkdir -p "$DEST"
DEST=$(cd "$DEST" && pwd)

#### Go: core/mobile -> ThroneCore.aar ####
bind() {
  with_patched_core gomobile bind -v -o "$1" -target "$2" -androidapi 24 -javapkg=io.throneproj -libname=throne -trimpath \
    -ldflags "$3" -tags "$TAGS" ./mobile
}

bind "$DEST/ThroneCore.aar" android/arm64,android/amd64 "$CORE_LDFLAGS"

# armeabi-v7a has more than 32 MB of text. Go decides whether a call needs a trampoline from its own layout and the
# symbol start (golang/go#58425), so calls just past that range are left to lld, whose range thunks drop the offset
# into runtime.duffcopy/duffzero and corrupt the stack. -debugtramp=2 routes every cross-package call through Go's
# own trampolines instead.
ARM_DIR=$(mktemp -d)
bind "$ARM_DIR/ThroneCore.aar" android/arm "$CORE_LDFLAGS -debugtramp=2"
python3 - "$DEST/ThroneCore.aar" "$ARM_DIR/ThroneCore.aar" <<'EOF'
import os, sys, zipfile

main, arm = sys.argv[1:3]
prefix = "jni/armeabi-v7a/"
tmp = main + ".tmp"
with zipfile.ZipFile(main) as base, zipfile.ZipFile(arm) as src, zipfile.ZipFile(tmp, "w") as out:
    for info in base.infolist():
        if not info.filename.startswith(prefix):
            out.writestr(info, base.read(info))
    libs = [info for info in src.infolist() if info.filename.startswith(prefix)]
    if not libs:
        sys.exit("android/arm AAR has no " + prefix)
    for info in libs:
        out.writestr(info, src.read(info))
os.replace(tmp, main)
EOF
rm -rf "$ARM_DIR"
