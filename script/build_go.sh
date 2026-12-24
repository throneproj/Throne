#!/bin/bash
set -e

TAGS="with_clash_api,with_quic,with_wireguard,with_utls,with_dhcp,with_tailscale,with_openvpn,with_openconnect,with_ikev2,with_sstp,badlinkname,tfogo_checklinkname0"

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
VERSION_SINGBOX=$(go list -m -f '{{.Version}}' github.com/sagernet/sing-box)
# tlsdemote256ecc=0: Go 1.27.5 moved the default TLS key share from X25519 to P-384; keep the ClientHello unchanged
# x509sslcertoverrideplatform=0: since Go 1.27 SSL_CERT_FILE and SSL_CERT_DIR would replace the Windows and macOS certificate store
go build -v -o "$DEST" -trimpath -ldflags "-w -s -X 'github.com/sagernet/sing-box/constant.Version=${VERSION_SINGBOX}' -X 'runtime.godebugDefault=multipathtcp=0,tlsdemote256ecc=0,x509sslcertoverrideplatform=0' -checklinkname=0" -tags "$TAGS"
popd
