#!/bin/bash
set -e

source "$(dirname "$0")/go_core.sh"
TAGS="$CORE_DESKTOP_TAGS"

rm -rf "$DEST"
mkdir -p "$DEST"

# NO_UPDATER: source builds (the Makefile) update by rebuilding.
if [[ ( "$GOOS" == "windows" || "$GOOS" == "linux" ) && -z "$NO_UPDATER" ]]; then
    FILE=$([[ "$GOOS" == "windows" ]] && echo "updater-windows-x${GOARCH: -2}.exe" || echo "updater-linux-$GOARCH")
    curl -fLso "$DEST/updater$([[ "$GOOS" == "windows" ]] && echo ".exe")" "https://github.com/throneproj/updater/releases/latest/download/$FILE"
    [[ "$GOOS" == "linux" ]] && chmod +x "$DEST/updater"
fi

case "$GOOS" in
  windows)
    export CGO_ENABLED=0
    # cronet-go has no windows/386 library
    if [[ "$GOARCH" != "386" ]]; then
      TAGS+=",with_purego,with_naive_outbound"
    fi
    ;;
  darwin)
    TAGS+=",with_naive_outbound"
    export CGO_ENABLED=1 CGO_LDFLAGS="-weak_framework UniformTypeIdentifiers"
    # cgo otherwise builds for the runner's SDK and hard-links every API newer than the app's floor
    export MACOSX_DEPLOYMENT_TARGET=11.0
    ;;
  linux)
    TAGS+=",with_naive_outbound"
    # CRONET_PUREGO (the Makefile) loads libcronet.so at run time: linking libcronet.a needs lld 19 or newer for its CREL relocations.
    if [[ -n "$CRONET_PUREGO" ]]; then
      TAGS+=",with_purego"
    fi
    export CGO_ENABLED=1
    ;;
esac

#### Go: core ####
pushd core
pushd gen
protoc -I . --go_out=. --go-grpc_out=. libcore.proto
popd
if [[ "$GOOS" == "windows" ]]; then
  # sing-tun loads this only from beside the core, and only the very build it carries.
  go mod download github.com/sagernet/sing-tun
  install -m 644 "$(go list -m -f '{{.Dir}}' github.com/sagernet/sing-tun)/internal/wintun/${GOARCH/#386/x86}/wintun.dll" "$DEST/"
fi
if [[ "$GOOS" == "windows" && "$TAGS" == *with_naive_outbound* ]]; then
  # The lib module ships the DLL, so it is always the binding's generation.
  CRONET_LIB=github.com/sagernet/cronet-go/lib/windows_$GOARCH
  go mod download $CRONET_LIB
  install -m 644 "$(go list -m -f '{{.Dir}}' $CRONET_LIB)/libcronet.dll" "$DEST/"
fi
if [[ "$GOOS" == "linux" && -n "$CRONET_PUREGO" ]]; then
  CRONET_LIB=github.com/sagernet/cronet-go/lib/linux_$GOARCH
  go mod download $CRONET_LIB
  install -m 644 "$(go list -m -f '{{.Dir}}' $CRONET_LIB)/libcronet.so" "$DEST/"
fi
if [[ "$GOOS" == "darwin" ]]; then
  # cgo cannot detect a binding/lib ABI skew, so compare the headers the darwin lib was built against.
  CRONET_LIB=github.com/sagernet/cronet-go/lib/darwin_$GOARCH
  go mod download github.com/sagernet/cronet-go $CRONET_LIB
  CRONET_LIB_INCLUDE="$(go list -m -f '{{.Dir}}' $CRONET_LIB)/include"
  for header in "$(go list -m -f '{{.Dir}}' github.com/sagernet/cronet-go)"/include/*.h; do
    cmp -s "$header" "$CRONET_LIB_INCLUDE/${header##*/}" || { echo "cronet-go binding and $CRONET_LIB differ in ${header##*/}" >&2; exit 1; }
  done
fi
go build -v -o "$DEST" -trimpath -ldflags "$CORE_LDFLAGS" -tags "$TAGS"
popd
