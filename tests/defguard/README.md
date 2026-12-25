# Defguard integration (experimental)

This change adds a local Defguard profile to the desktop editor. One enrolled
device can be reused for multiple location profiles, which can be chosen in
Throne's existing routing rules and chains. The connection uses sing-box's
WireGuard endpoint; it does **not** start a second system-wide VPN. The release build script
ships an ordinary unprivileged `ThroneDefguard` executable next to the GUI,
separate from the possibly elevated ThroneCore.

## Try it

1. Add a profile of type **Defguard**, then select **Enroll Defguard device…**.
2. Enter the HTTPS Defguard Edge URL and an enrollment/activation token issued
   by the administrator. Enter a device name and confirm registration.
3. If needed, finish account password activation and required TOTP/email MFA
   registration. Save any recovery codes privately.
4. Select one of the device's locations and save the profile. Create additional
   profiles from the same device as needed.
5. Use the saved profile in a regular routing rule. Start an interactive
   connection and complete the location MFA. A server-authorized session PSK
   is used only for the running WireGuard endpoint.

Device credentials are stored in the current user's Qt AppLocalDataLocation
under `defguard-devices`; on Unix the directory/files use owner-only
permissions. The normal profile database stores a local credential reference,
not the token, private key or session PSK. Profile sharing and offline latency
tests do not perform sign-in. A failed MFA is a failed start, never a fallback
to direct. Multiple rules may name one location profile; duplicating that same
outbound in different paths is not supported yet.

## Limits / validation required

- Code-based TOTP and email, OIDC browser sign-in, and compatible multi-step
  flows are implemented against the public Defguard Edge HTTP protocol.
- FIDO2, biometric/mobile approval, device posture, service locations, and
  restrictive instance-wide routing policies are not implemented. Unsupported
  policies and required factors fail closed, without attempting to bypass the
  server. For those cases use the official client.
- Desktop interactive starts only. No headless or unattended MFA yet.
- The helper does not modify or bypass the kill switch. If the current
  system policy blocks access to Edge before a connection starts, sign-in
  fails.
- The endpoint uses the server's AllowedIPs. For private DNS names configure
  the location's advertised DNS in the appropriate Throne routing DNS rules;
  this change does not replace global DNS or install system routes.
- Enterprise configuration refresh is attempted before each connection when
  the server provides it. Periodic refresh during a connected session,
  credential removal/revocation UI and automatic MFA renewal remain follow-ups.
- Live enrollment, authentication, DNS, routing and reconnect must be tested
  against an actual Defguard deployment before release. The mock tests do not
  claim real-server compatibility. Do not use an existing production device
  for the first test; use a disposable location/device.

## Tests

From the repo root with Go 1.27 and a Qt 6 development environment:

```sh
(cd core && go test -race ./internal/defguard)
c++ -std=c++20 -fPIC -I. \
  $(pkg-config --cflags Qt6Core) \
  src/configs/DefguardStart.cpp tests/defguard/start_test.cpp \
  $(pkg-config --libs Qt6Core) -o /tmp/throne-defguard-start-test
/tmp/throne-defguard-start-test
```

The Go test suite uses local HTTPS mock servers for device enrollment, invalid
MFA codes, valid and missing PSKs, redirect rejection, key generation, and
multi-step code/SSO protocol exchanges. The Qt test verifies the routing
start boundary, retained route tags and detours, rejection/cancellation and
duplicate/foreign endpoint markers.
