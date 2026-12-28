# Sourced by everything that builds the Go core: the build tags and linker settings all of them share.
# It sets variables instead of printing: a failure inside another command's $(...) would not stop the build.
CORE_TAGS="with_clash_api,with_quic,with_wireguard,with_utls,with_openvpn,with_openconnect,with_ikev2,with_sstp,with_tailscale,with_netbird,badlinkname,tfogo_checklinkname0"
CORE_DESKTOP_TAGS="$CORE_TAGS,with_dhcp"
CORE_ANDROID_TAGS="$CORE_TAGS,with_gvisor,with_naive_outbound"

# tlsdemote256ecc=0: Go 1.27.5 moved the default TLS key share from X25519 to P-384; keep the ClientHello unchanged
# x509sslcertoverrideplatform=0: since Go 1.27 SSL_CERT_FILE and SSL_CERT_DIR would replace the Windows and macOS certificate store
CORE_GODEBUG="multipathtcp=0,tlsdemote256ecc=0,x509sslcertoverrideplatform=0"
VERSION_SINGBOX=$(go list -C "$(dirname "${BASH_SOURCE[0]}")/../core" -m -f '{{.Version}}' github.com/sagernet/sing-box)
CORE_LDFLAGS="-w -s -checklinkname=0 -X github.com/sagernet/sing-box/constant.Version=$VERSION_SINGBOX -X runtime.godebugDefault=$CORE_GODEBUG"
