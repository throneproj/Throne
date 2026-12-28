module ThroneCore

go 1.27

require (
	github.com/Mahdi-zarei/speedtest-go v1.7.13-0.20261127160606-f658d6e5ea1c
	github.com/andybalholm/brotli v1.3.0
	github.com/dustin/go-humanize v1.1.0
	github.com/go-ole/go-ole v1.3.0
	github.com/gofrs/uuid/v5 v5.5.1
	github.com/google/shlex v0.0.0-20191202100458-e7afc7fbc510
	github.com/klauspost/compress v1.21.0
	github.com/miekg/dns v1.1.74
	github.com/sagernet/gomobile v0.1.13
	github.com/sagernet/netlink v0.0.0-20261125120807-b006b90aa077
	github.com/sagernet/nftables v0.3.0-mod.4.0.20261114074246-0b310c3e010b
	github.com/sagernet/quic-go v0.66.0-sing-box-mod.1.0.20261224143104-80da2e178c54
	github.com/sagernet/sing v0.9.7-0.20261228055619-d56611d3a94d
	github.com/sagernet/sing-box v1.15.0-beta.6
	github.com/sagernet/sing-tun v0.9.7-0.20261228091243-a487cbded42e
	github.com/tailscale/go-winio v0.0.0-20231025203758-c4f33415bf55
	github.com/xtls/xray-core v1.260327.1-0.20260908222543-52a412d9e2f5
	go4.org/netipx v0.0.0-20260823151212-3075585bcbeb
	golang.org/x/crypto v0.62.0
	golang.org/x/net v0.65.0
	golang.org/x/sys v0.51.0
	google.golang.org/grpc v1.86.0
	google.golang.org/protobuf v1.36.12
)

replace github.com/xtls/xray-core => github.com/throneproj/xray-core v1.251015.1-0.20261223140228-6347fce92e09

replace github.com/sagernet/sing-box => github.com/throneproj/sing-box v1.11.16-0.20261228161638-337c5b9c76ca

replace github.com/sagernet/sing-wireguard => github.com/throneproj/sing-wireguard v0.0.0-20261228160157-c8b065c96843

replace github.com/sagernet/sing => github.com/throneproj/sing v0.9.4-0.20261228151332-2c474626c5c6

// sing-netbird derives a low-order key at init, on which nacl/box panics since v0.60.0; drop this once it no longer does.
replace golang.org/x/crypto => golang.org/x/crypto v0.59.0

replace github.com/metacubex/utls => github.com/throneproj/utls v0.0.0-20261122110438-55d28d9fd9a0

require (
	filippo.io/bigmod v0.1.0 // indirect
	filippo.io/edwards25519 v1.2.0 // indirect
	github.com/RyuaNerin/go-krypto v1.3.0 // indirect
	github.com/SUDOKU-ASCII/tsudoku v0.0.0-20261228120510-0834569f1bba // indirect
	github.com/ajg/form v1.5.1 // indirect
	github.com/anchore/go-lzo v0.1.0 // indirect
	github.com/anmitsu/go-shlex v0.0.0-20200514113438-38f4b401e2be // indirect
	github.com/apernet/quic-go v0.65.1-0.20261109005002-2895f039137a // indirect
	github.com/caddyserver/certmagic v0.25.3-0.20260421143802-60d9d8b415d6 // indirect
	github.com/caddyserver/zerossl v0.1.5 // indirect
	github.com/cilium/ebpf v0.22.0 // indirect
	github.com/coder/websocket v1.8.15 // indirect
	github.com/coreos/go-oidc/v3 v3.17.0 // indirect
	github.com/creack/pty v1.1.24 // indirect
	github.com/cretz/bine v0.2.0 // indirect
	github.com/database64128/netx-go v0.1.1 // indirect
	github.com/database64128/tfo-go/v2 v2.4.0 // indirect
	github.com/dblohm7/wingoes v0.0.0-20260526185140-fb298caac7ca // indirect
	github.com/dgryski/go-camellia v0.0.0-20191119043421-69a8a13fb23d // indirect
	github.com/ebitengine/purego v0.11.3 // indirect
	github.com/enfein/mieru/v3 v3.41.0 // indirect
	github.com/florianl/go-nfqueue/v2 v2.1.0 // indirect
	github.com/flynn/noise v1.1.0 // indirect
	github.com/fsnotify/fsnotify v1.10.1 // indirect
	github.com/fxamacker/cbor/v2 v2.9.3 // indirect
	github.com/gaissmai/bart v0.29.0 // indirect
	github.com/ghodss/yaml v1.0.1-0.20220118164431-d8423dcdf344 // indirect
	github.com/go-chi/chi/v5 v5.3.0 // indirect
	github.com/go-chi/render v1.0.3 // indirect
	github.com/go-jose/go-jose/v4 v4.1.9 // indirect
	github.com/gobwas/httphead v0.1.0 // indirect
	github.com/gobwas/pool v0.2.1 // indirect
	github.com/godbus/dbus/v5 v5.2.2 // indirect
	github.com/google/btree v1.1.3 // indirect
	github.com/google/certificate-transparency-go v1.3.2 // indirect
	github.com/google/go-cmp v0.7.0 // indirect
	github.com/google/gopacket v1.1.19 // indirect
	github.com/google/uuid v1.6.0 // indirect
	github.com/gorilla/websocket v1.5.4-0.20240701034025-d67f41855da4 // indirect
	github.com/hashicorp/yamux v0.1.2 // indirect
	github.com/hdevalence/ed25519consensus v0.2.0 // indirect
	github.com/huin/goupnp v1.3.0 // indirect
	github.com/insomniacslk/dhcp v0.0.0-20260901064844-234b97448fae // indirect
	github.com/jackpal/go-nat-pmp v1.0.2 // indirect
	github.com/jsimonetti/rtnetlink v1.4.2 // indirect
	github.com/juju/ratelimit v1.0.2 // indirect
	github.com/klauspost/cpuid/v2 v2.4.2 // indirect
	github.com/klauspost/reedsolomon v1.14.1 // indirect
	github.com/koron/go-ssdp v0.0.4 // indirect
	github.com/kr/fs v0.1.0 // indirect
	github.com/libdns/acmedns v0.5.0 // indirect
	github.com/libdns/alidns v1.0.6 // indirect
	github.com/libdns/cloudflare v0.2.2 // indirect
	github.com/libdns/libdns v1.1.1 // indirect
	github.com/libp2p/go-nat v1.0.1-0.20250821073202-01afc089f138 // indirect
	github.com/libp2p/go-netroute v0.2.1 // indirect
	github.com/logrusorgru/aurora v2.0.3+incompatible // indirect
	github.com/mdlayher/netlink v1.11.2 // indirect
	github.com/mdlayher/socket v0.7.0 // indirect
	github.com/metacubex/utls v1.9.0-alpha.1 // indirect
	github.com/mholt/acmez/v3 v3.1.6 // indirect
	github.com/molecule-man/go-brrr v1.2.0 // indirect
	github.com/pelletier/go-toml v1.9.5 // indirect
	github.com/pierrec/lz4/v4 v4.1.26 // indirect
	github.com/pion/dtls/v3 v3.1.16 // indirect
	github.com/pion/logging v0.2.4 // indirect
	github.com/pion/stun/v3 v3.1.7 // indirect
	github.com/pion/transport/v4 v4.1.0 // indirect
	github.com/pion/transport/v5 v5.0.0 // indirect
	github.com/pires/go-proxyproto v0.16.0 // indirect
	github.com/pkg/errors v0.9.1 // indirect
	github.com/pkg/sftp v1.13.10 // indirect
	github.com/quic-go/qpack v0.6.0 // indirect
	github.com/refraction-networking/utls v1.8.3-0.20261108164504-a13c59ffe98b // indirect
	github.com/robfig/cron/v3 v3.0.1 // indirect
	github.com/rogpeppe/go-internal v1.16.0 // indirect
	github.com/sagernet/bbolt v0.0.0-20261124060517-2ab7bd6d2bff // indirect
	github.com/sagernet/cors v1.2.1 // indirect
	github.com/sagernet/cronet-go v0.0.0-20261219121230-29b0a1b87e3e // indirect
	github.com/sagernet/cronet-go/all v0.0.0-20261219121230-29b0a1b87e3e // indirect
	github.com/sagernet/cronet-go/lib/android_386 v0.0.0-20261219120536-6931229edef8 // indirect
	github.com/sagernet/cronet-go/lib/android_amd64 v0.0.0-20261219120536-6931229edef8 // indirect
	github.com/sagernet/cronet-go/lib/android_arm v0.0.0-20261219120536-6931229edef8 // indirect
	github.com/sagernet/cronet-go/lib/android_arm64 v0.0.0-20261219120536-6931229edef8 // indirect
	github.com/sagernet/cronet-go/lib/darwin_amd64 v0.0.0-20261219120536-6931229edef8 // indirect
	github.com/sagernet/cronet-go/lib/darwin_arm64 v0.0.0-20261219120536-6931229edef8 // indirect
	github.com/sagernet/cronet-go/lib/ios_amd64_simulator v0.0.0-20261219120536-6931229edef8 // indirect
	github.com/sagernet/cronet-go/lib/ios_arm64 v0.0.0-20261219120536-6931229edef8 // indirect
	github.com/sagernet/cronet-go/lib/ios_arm64_simulator v0.0.0-20261219120536-6931229edef8 // indirect
	github.com/sagernet/cronet-go/lib/linux_386 v0.0.0-20261219120536-6931229edef8 // indirect
	github.com/sagernet/cronet-go/lib/linux_386_musl v0.0.0-20261219120536-6931229edef8 // indirect
	github.com/sagernet/cronet-go/lib/linux_amd64 v0.0.0-20261219120536-6931229edef8 // indirect
	github.com/sagernet/cronet-go/lib/linux_amd64_musl v0.0.0-20261219120536-6931229edef8 // indirect
	github.com/sagernet/cronet-go/lib/linux_arm v0.0.0-20261219120536-6931229edef8 // indirect
	github.com/sagernet/cronet-go/lib/linux_arm64 v0.0.0-20261219120536-6931229edef8 // indirect
	github.com/sagernet/cronet-go/lib/linux_arm64_musl v0.0.0-20261219120536-6931229edef8 // indirect
	github.com/sagernet/cronet-go/lib/linux_arm_musl v0.0.0-20261219120536-6931229edef8 // indirect
	github.com/sagernet/cronet-go/lib/linux_loong64 v0.0.0-20261219120536-6931229edef8 // indirect
	github.com/sagernet/cronet-go/lib/linux_loong64_musl v0.0.0-20261219120536-6931229edef8 // indirect
	github.com/sagernet/cronet-go/lib/linux_mips64le v0.0.0-20261219120536-6931229edef8 // indirect
	github.com/sagernet/cronet-go/lib/linux_mipsle v0.0.0-20261219120536-6931229edef8 // indirect
	github.com/sagernet/cronet-go/lib/linux_mipsle_musl v0.0.0-20261219120536-6931229edef8 // indirect
	github.com/sagernet/cronet-go/lib/linux_riscv64 v0.0.0-20261219120536-6931229edef8 // indirect
	github.com/sagernet/cronet-go/lib/linux_riscv64_musl v0.0.0-20261219120536-6931229edef8 // indirect
	github.com/sagernet/cronet-go/lib/tvos_amd64_simulator v0.0.0-20261219120536-6931229edef8 // indirect
	github.com/sagernet/cronet-go/lib/tvos_arm64 v0.0.0-20261219120536-6931229edef8 // indirect
	github.com/sagernet/cronet-go/lib/tvos_arm64_simulator v0.0.0-20261219120536-6931229edef8 // indirect
	github.com/sagernet/cronet-go/lib/windows_amd64 v0.0.0-20261219120536-6931229edef8 // indirect
	github.com/sagernet/cronet-go/lib/windows_arm64 v0.0.0-20261219120536-6931229edef8 // indirect
	github.com/sagernet/fswatch v0.1.3-0.20261206004412-0f3da2cc8c36 // indirect
	github.com/sagernet/gliderssh v0.3.4-0.20261220033922-3c435f70482b // indirect
	github.com/sagernet/gvisor v0.0.0-20260727.0-sing-box-mod.1 // indirect
	github.com/sagernet/sing-anytls v0.0.0-20261130041010-3d7db6ab4eb1 // indirect
	github.com/sagernet/sing-cloudflared v0.1.4-0.20261228133244-51adfce56aec // indirect
	github.com/sagernet/sing-ikev2 v0.0.0-20261228091829-f5e460948da9 // indirect
	github.com/sagernet/sing-mux v0.3.10-0.20261223024355-29cb9368ad34 // indirect
	github.com/sagernet/sing-netbird v0.0.0-20261228130444-6569766d03f4 // indirect
	github.com/sagernet/sing-openconnect v0.1.1-0.20261228091728-e3b3a9a14116 // indirect
	github.com/sagernet/sing-openvpn v0.1.1-0.20261228091758-432bb65cebc1 // indirect
	github.com/sagernet/sing-quic v0.7.2-0.20261228055929-c0505a53b223 // indirect
	github.com/sagernet/sing-shadowsocks v0.2.9-0.20261222105445-c2a6315dad87 // indirect
	github.com/sagernet/sing-shadowsocks2 v0.2.2-0.20261222105445-5a07ac6276e6 // indirect
	github.com/sagernet/sing-shadowtls v0.2.2-0.20261130041900-48a23e99c5db // indirect
	github.com/sagernet/sing-snell v0.0.0-20261222102955-6be4ed9421fb // indirect
	github.com/sagernet/sing-sstp v0.0.0-20261228091910-f006d98ef71e // indirect
	github.com/sagernet/sing-tailscale v0.0.0-20261228112447-612e413d9fa9 // indirect
	github.com/sagernet/sing-usbip v0.0.0-20261221003954-546702904739 // indirect
	github.com/sagernet/sing-vmess v0.2.9-0.20261223024356-cfd88b812f47 // indirect
	github.com/sagernet/sing-wireguard v0.0.0-20261228091408-f65efc98dbd8 // indirect
	github.com/sagernet/smux v1.5.50-sing-box-mod.1 // indirect
	github.com/sagernet/ws v0.0.0-20231204124109-acfe8907c854 // indirect
	github.com/smallstep/pkcs7 v0.1.1 // indirect
	github.com/tjfoc/gmsm v1.4.1 // indirect
	github.com/u-root/uio v0.0.0-20240224005618-d2acac8f3701 // indirect
	github.com/vishvananda/netlink v1.3.1 // indirect
	github.com/vishvananda/netns v0.0.5 // indirect
	github.com/wlynxg/anet v0.0.5 // indirect
	github.com/x448/float16 v0.8.4 // indirect
	github.com/xtaci/kcp-go/v5 v5.6.73 // indirect
	github.com/xtls/reality v0.0.0-20261108101329-4bb46b2afd8b // indirect
	github.com/youmark/pkcs8 v0.0.0-20240726163527-a2c0da244d78 // indirect
	github.com/yuin/gopher-lua v1.1.2 // indirect
	github.com/zeebo/blake3 v0.2.4 // indirect
	go.uber.org/multierr v1.11.0 // indirect
	go.uber.org/zap v1.27.1 // indirect
	go.uber.org/zap/exp v0.3.0 // indirect
	golang.org/x/crypto/x509roots/fallback v0.0.0-20261020153306-9f2b28d4331a // indirect
	golang.org/x/exp v0.0.0-20261221221335-b60be12c2001 // indirect
	golang.org/x/mod v0.44.0 // indirect
	golang.org/x/oauth2 v0.38.0 // indirect
	golang.org/x/sync v0.25.0 // indirect
	golang.org/x/text v0.45.0 // indirect
	golang.org/x/time v0.16.0 // indirect
	golang.zx2c4.com/wintun v0.0.0-20230126152724-0fa3db229ce2 // indirect
	golang.zx2c4.com/wireguard v0.0.0-20250521234502-f333402bd9cb // indirect
	golang.zx2c4.com/wireguard/windows v1.1.1 // indirect
	google.golang.org/genproto/googleapis/rpc v0.0.0-20260921155816-b14227669459 // indirect
	gopkg.in/yaml.v2 v2.4.0 // indirect
	layeh.com/gopher-luar v1.0.11 // indirect
	lukechampine.com/blake3 v1.5.3 // indirect
	zombiezen.com/go/capnproto2 v2.18.2+incompatible // indirect
)

// Built by github.com/throneproj/cronet-go with parhelia512's macOS 10.15 patch; script/build_go.sh checks it against the binding's headers.
replace github.com/sagernet/cronet-go/lib/darwin_amd64 => github.com/throneproj/cronet-go/lib/darwin_amd64 v0.0.0-20261220012007-ec91b7844222

replace github.com/sagernet/cronet-go/lib/darwin_arm64 => github.com/throneproj/cronet-go/lib/darwin_arm64 v0.0.0-20261220012007-ec91b7844222

replace github.com/sagernet/sing-openvpn => github.com/throneproj/sing-openvpn v0.1.1-0.20261228151341-9ff963b79814

replace github.com/sagernet/sing-openconnect => github.com/throneproj/sing-openconnect v0.1.1-0.20261228151342-57bd47389859
