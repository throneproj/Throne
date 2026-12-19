#!/bin/bash
set -e

# Android AAR of core/mobile via the sagernet gomobile fork (gomobile + gobind on PATH, JDK 17,
# ANDROID_HOME/ANDROID_NDK_HOME set). No protoc step: core/mobile does not import gen.
TAGS="with_gvisor,with_quic,with_wireguard,with_utls,with_clash_api,with_openvpn,with_openconnect,with_ikev2,with_sstp,with_naive_outbound,badlinkname,tfogo_checklinkname0"
DEST=${DEST:-$PWD/deployment/android}

mkdir -p "$DEST"

#### Go: core/mobile -> ThroneCore.aar ####
pushd core
VERSION_SINGBOX=$(go list -m -f '{{.Version}}' github.com/sagernet/sing-box)
LDFLAGS="-s -w -checklinkname=0 -X github.com/sagernet/sing-box/constant.Version=${VERSION_SINGBOX} -X runtime.godebugDefault=multipathtcp=0,tlsdemote256ecc=0"
bind() {
  gomobile bind -v -o "$1" -target "$2" -androidapi 24 -javapkg=io.throneproj -libname=throne -trimpath \
    -ldflags "$3" -tags "$TAGS" ./mobile
}

bind "$DEST/ThroneCore.aar" android/arm64,android/amd64 "$LDFLAGS"

# armeabi-v7a has more than 32 MB of text. Go decides whether a call needs a trampoline from its own layout and the
# symbol start (golang/go#58425), so calls just past that range are left to lld, whose range thunks drop the offset
# into runtime.duffcopy/duffzero and corrupt the stack. -debugtramp=2 routes every cross-package call through Go's
# own trampolines instead.
ARM_DIR=$(mktemp -d)
bind "$ARM_DIR/ThroneCore.aar" android/arm "$LDFLAGS -debugtramp=2"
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
popd
