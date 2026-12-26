# Sourced by everything that builds the Go core: the build tags and linker settings all of them share.
# It sets variables instead of printing: a failure inside another command's $(...) would not stop the build.
CORE_TAGS="with_clash_api,with_quic,with_wireguard,with_utls,with_openvpn,with_openconnect,with_ikev2,with_sstp,badlinkname,tfogo_checklinkname0"
CORE_DESKTOP_TAGS="$CORE_TAGS,with_dhcp,with_tailscale"
CORE_ANDROID_TAGS="$CORE_TAGS,with_gvisor,with_naive_outbound"

# tlsdemote256ecc=0: Go 1.27.5 moved the default TLS key share from X25519 to P-384; keep the ClientHello unchanged
# x509sslcertoverrideplatform=0: since Go 1.27 SSL_CERT_FILE and SSL_CERT_DIR would replace the Windows and macOS certificate store
CORE_GODEBUG="multipathtcp=0,tlsdemote256ecc=0,x509sslcertoverrideplatform=0"
CORE_DIR=$(cd "$(dirname "${BASH_SOURCE[0]}")/../core" && pwd)
VERSION_SINGBOX=$(go list -C "$CORE_DIR" -m -f '{{.Version}}' github.com/sagernet/sing-box)
CORE_LDFLAGS="-w -s -checklinkname=0 -X github.com/sagernet/sing-box/constant.Version=$VERSION_SINGBOX -X runtime.godebugDefault=$CORE_GODEBUG"

# Remove this local patch once the pinned Throne sing-box fork includes the DNS fix.
# gomobile builds its own module from go list, so both it and go build must see
# the replacement in go.mod. Keep the checkout and shared Go module cache intact.
with_patched_core() (
    set -e
    local work sing_box
    work=$(mktemp -d)
    trap 'rm -rf "$work"' EXIT
    export GOWORK=off
    cp -R "$CORE_DIR" "$work/core"
    cd "$work/core"
    go mod download github.com/sagernet/sing-box
    sing_box=$(go list -m -f '{{.Dir}}' github.com/sagernet/sing-box)
    cp -R "$sing_box" "$work/sing-box"
    chmod -R u+w "$work/sing-box"
    patch -s -f -F 0 -p1 -d "$work/sing-box" < patches/sing-box-dns.patch
    go mod edit -replace=github.com/sagernet/sing-box=../sing-box
    "$@"
)

generate_core_proto() (
    cd gen
    protoc -I . --go_out=. --go-grpc_out=. libcore.proto
)
