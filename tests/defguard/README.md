# Defguard integration (experimental)

One enrolled device can be reused for multiple Defguard location profiles in
Throne's desktop editor. Use those profiles in routing rules and chains. The
connection uses sing-box's WireGuard endpoint. The release build script ships
an unprivileged `ThroneDefguard` executable next to the GUI, separate from the
possibly elevated ThroneCore.

## Try it

1. Add a profile of type **Defguard**. If the editor lists saved devices,
   select **New device…** in the **Device** list to register another one.
   Registration, account setup and location selection share the profile editor.
2. For an existing account, leave **Add device (Client Activation)** selected.
   In the Defguard portal, go to **My Profile → Devices → Add new device →
   Client Activation**. Copy the URL and token from **Show advanced configuration**.
   Enter the HTTPS Edge URL, one-time token and a device name in Throne.
   Select **Check token**, then check the host and account before confirming
   registration. If the name is taken, Throne offers an unused name or asks
   to verify a matching local device using its public key. Edit the name on
   the confirmation page.
   Adding a device keeps the account's password and MFA settings.
3. Only for an initial invitation, choose **Activate account by invitation**
   before submitting the token. Set any required password before the device is created.
   Complete TOTP or email setup if requested. If Defguard rejects a weak
   password or an invalid code, correct it in the same session. Save any
   recovery codes privately, including those shown if activation fails.
4. Select a location and check whether it requires MFA at connection time.
   Save the profile. You can use the same device for additional locations.
5. Use the saved profile in a routing rule. Start an interactive connection
   and complete the location MFA. For TOTP, enter a code manually or select
   an existing TOTP entry from OTP Manager for this sign-in.

Throne asks for a code after Edge accepts the MFA request. If the connection
fails before the prompt, check whether the current profile can reach Edge.
When starting without a running profile and with the kill switch enabled,
ThroneCore uses the configured direct DNS servers, including the rules
for racing multiple resolvers.

**Refresh locations** updates an existing device. Enterprise instances are
also polled before each interactive start. Other instances require a fresh
configuration token for manual refresh. Throne checks the instance, account
and device identity before replacing the saved configuration. If a location
disappears, choose another explicitly.

## Routing by AllowedIPs

For a split tunnel, add a domain, suffix, keyword or domain regex rule pointing
to the Defguard profile. Throne uses the location's DNS for those names when
DNS routing is enabled. If an application connects by IP after resolving a
name, an additional rule matches the location's advertised networks. This
also covers connections by IP alone. The same behavior applies when Defguard
is the default outbound.

Throne builds these rules in memory at each connection start, after device
refresh and successful authorization. The rule tester labels them
**Defguard AllowedIPs**. A generic private-network direct rule and its L3
bridge copy come after the automatic rules. The TUN bypass keeps neighboring
addresses outside the tunnel. Both classic exclusions and Linux auto-redirect
are supported.

- Explicit CIDR-only routes and rejections take precedence. If two locations
  advertise overlapping ranges, the first matching site rule takes precedence,
  followed by the default outbound.
- A rule restricted to an app, port, network or inbound does not by itself
  enable general IP routing. Intermediate chain hops, selector members and
  raw route profiles do not opt in.
- Default routes, prefixes overlapping loopback, multicast or other reserved
  destinations, and invalid prefixes are skipped for automatic routing.
  The WireGuard peer retains the original AllowedIPs.
- A manual copy of AllowedIPs is optional. An enabled manual rule keeps its
  saved addresses even if the server later removes them. To track the server
  automatically, keep the site rule and disable the redundant CIDR rule when
  switching to the updated build. Changes take effect on reconnect.

## Latency and speed tests

Build the desktop app and ThroneCore together. Connect a Defguard profile as
the main profile or use it as the destination of a routing rule. Select that
profile in the list and run latency, speed or a compound test. Each test uses
the selected live WireGuard endpoint without another MFA prompt. An older
core rejects the request before it can send a private URL through another exit.
For a chain or group proxy, select the main profile to test the whole path.

For a split tunnel, latency measures the first DNS reply from a resolver
advertised by the location and covered by its AllowedIPs. With no matching
resolver, Throne uses the configured latency URL. Choose an internal address
for this case. Public stall checks are disabled for split tunnels.

Set **Simple Download URL** to a direct HTTP or HTTPS file inside the location.
The public default is unsuitable for a private network. Use an IP address
if the location has no reachable DNS server. For a split tunnel Throne measures
download only, regardless of the global speed mode. It resolves the file host
through the location's DNS and rejects redirects, HTML login pages and empty
responses. Full tunnels keep their usual speed mode.

For a group test, include an active secondary Defguard profile, a disconnected
location and an ordinary proxy. The disconnected location keeps its last
measurements. The ordinary proxy uses its own test configuration. Switch
connections during a measurement to check that late results are discarded.
Scheduled tests never initiate Defguard sign-in.

The API preserves saved values in `results` when a probe is skipped. Check
`skipped` on a completed test job for the affected `profile_id`, test `kind`
and `reason`. A disconnected location returns `defguard_not_connected`.
Missing or unsuitable file URLs return `simple_download_url_required`.
An unavailable measurement RPC returns `live_probe_unavailable`, and a
connection change during a probe can return `connection_changed`.

## Interrupted enrollment

The device-only flow never sets a password or reconfigures account MFA.
Edge can report an active user with incomplete account setup (`is_active=true`,
`enrolled=false`). For a **Client Activation** token from the web portal,
Throne asks for confirmation before requesting a device from Edge. It checks
the account and public key in the returned configuration. If enrollment
requires MFA, Throne only offers MFA locations and requires a successful
server challenge for each connection. This restriction survives polling
and backup until the server confirms completed enrollment. A missing or
invalid enrollment status stops registration.

Throne saves the validated device and its key as soon as Edge returns the
device configuration. If activation by invitation fails or is cancelled, select the device
marked **activation pending** and click **Continue enrollment…**. Provide a
valid enrollment token for the same account and server. If the session expired,
request a new token. Throne checks the device with Edge using the saved public
key. Select the invitation option again to finish an initial account activation.
Connections stay blocked until the server confirms activation. Repeating
TOTP setup can replace the previous authenticator secret and recovery codes.

If an older build lost the private key, a device name alone cannot restore it.
Restore a backup containing that device or choose a different name. Check with
the administrator before removing any old registration on the server.

## Where credentials live

- Each device occupies one row in `throne.db` in the `defguard_devices`
  table. The UUID is the primary key. The `device_json` column contains the
  WireGuard private key, account and location information, the polling token
  if issued and any static PSK for a location without MFA.
- The profile stores the device UUID, location ID and display name. The
  desktop skips these profiles when sharing links or QR codes.
- **The database and profile backups contain unencrypted keys.** Selecting
  **Profiles** includes all saved devices, including pending activations,
  in local and WebDAV archives. Clear **Profiles** to exclude them. Restoring profiles
  in the desktop app replaces the device table as well. Older archives that
  lack this table leave existing devices in place. The remote API refuses
  to import Defguard credentials from an untrusted archive.
- At startup Throne migrates valid files from the old
  `AppLocalDataLocation/defguard-devices` directory. A custom `-appdata`
  directory only imports devices referenced by its profiles. Throne checks
  the stored data before removing a migrated file. Invalid or conflicting
  files are left untouched.
- The integration does not persist the activation token, password, MFA codes,
  TOTP setup secret, recovery codes or session PSK. When selected, OTP Manager
  generates a code for the current sign-in. Its own seeds are stored in plain
  text in `otp_profiles.secret` in `throne.db`. Backups that include OTP entries
  also contain these seeds.
- **Forget device…** deletes the device row after confirmation. Existing
  archives retain their copies. Disconnect first and re-select a device in
  affected profiles. Server revocation and removal of OTP Manager entries
  are separate steps.

## Limits / validation required

- Code-based TOTP and email, OIDC browser sign-in, and compatible multi-step
  flows are implemented against the public Defguard Edge HTTP protocol.
- FIDO2, biometric/mobile approval, device posture, service locations, and
  restrictive instance-wide routing policies are not implemented. Unsupported
  policies and required factors fail closed, without attempting to bypass the
  server. For those cases use the official client.
- The window keeps interactive prompts for TOTP, email and OIDC. Headless
  and API starts use a single matching OTP Manager TOTP entry and fail closed
  when the location requires another factor or more than one entry matches.
- Update Throne, ThroneCore and ThroneDefguard together. With the kill switch
  armed, ThroneCore provides one authenticated loopback connection per Edge
  request. Before the first profile starts, the core connects only to the
  selected Edge using Throne's direct DNS configuration. A running profile
  handles the request with its own routing rules. A rejected request or an
  unavailable core stops the operation without a direct retry. The helper
  still verifies TLS and handles passwords, MFA and cookies. The kill switch
  rules stay in force. External OIDC browsers need a working route of their own.
- A site rule uses the advertised DNS servers over the same endpoint when
  available. Otherwise it keeps the global remote DNS. Automatic IP rules
  do not replace global DNS or modify saved routing profiles.
- Failed MFA stops the connection. Offline tests do not trigger sign-in.
  Multiple rules may name one location profile. Duplicating the same outbound
  in different paths is unsupported.
- Periodic refresh during an active connection, server-side revocation
  and automatic MFA renewal remain follow-ups.
- Live enrollment, authentication, DNS, routing and reconnect must be tested
  against an actual Defguard deployment before release. The mock tests do not
  claim real-server compatibility. Do not use an existing production device
  for the first test; use a disposable location/device.

## Tests

Run these commands from the repository root on Linux with Go 1.27, the project
build dependencies, `patch` and Qt 6 Test installed.

```sh
make test-go
cmake -S . -B build -DBUILD_TESTING=ON
cmake --build build --target defguard_device_test defguard_enrollment_test defguard_start_test defguard_widgets_test \
    defguard_ranges_test defguard_tun_test defguard_routes_test defguard_probes_test
ctest --test-dir build -R '^defguard_' --output-on-failure
```

The desktop and Android builds apply `core/patches/sing-box-dns.patch` in a
temporary copy of the pinned sing-box module. `make test-go` uses the same
patch and runs the core and sing-box DNS tests with the race detector.
Plain `go test ./...` in `core/` uses the original dependency and skips its tests.
With both protoc Go plugins on PATH, run just the DNS regression with
`./script/test_go.sh -run '^TestDNSResponseBetweenSettlementAndMatch$' -count=100`.
The test releases a successful reply between collecting DNS responses and
matching rules, while a second resolver returns SERVFAIL. It verifies that
the successful answer wins without querying the default resolver.

The Go suite uses local HTTPS mock servers for enrollment, error sanitization,
refresh, cookie handling, MFA, PSK validation, redirect rejection and multi-step
code/SSO exchanges. Kill switch tests exercise the local RPC, MFA startup
when only the second direct DNS server resolves Edge, one-use connections
over HTTP/2, certificate checks, a running profile's reject rule and stopping
the profile during sign-in. They do not install firewall rules.
The offscreen enrollment test drives the compact form
against an in-memory device database and a simulated Edge transport. It
checks for extra dialogs, name conflicts, saved key reuse, password and MFA
retries, recovery codes and resuming interrupted registration.

The other Qt tests cover location details after enrollment, MFA indicators,
password checks, device names and identity,
pending activation, migration, selective backup and restore, refresh and removal,
MFA policy checks, WireGuard endpoints, route tags and detours, cancellation and
duplicate or foreign endpoint markers. Routing tests cover refresh at sign-in,
explicit routes, TUN exclusions, IPv4 and IPv6, default routes and overlapping
locations.
