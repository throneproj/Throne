# Defguard integration (experimental)

One enrolled device can be reused for multiple Defguard location profiles in
Throne's desktop editor. Use those profiles in routing rules and chains. The
connection uses sing-box's WireGuard endpoint. The release build script ships
an unprivileged `ThroneDefguard` executable next to the GUI, separate from the
possibly elevated ThroneCore.

## Try it

1. Add a profile of type **Defguard**, then select **Enroll Defguard device…**.
2. For an existing account, leave **Add device (Client Activation)** selected.
   In the Defguard portal, go to **My Profile → Devices → Add new device →
   Client Activation**. Copy the URL and token from **Show advanced configuration**.
   Enter the HTTPS Edge URL, one-time token and a device name in Throne.
   Check the host and account before confirming registration. If the name
   is taken, Throne offers an unused
   name or asks to verify a matching local device using its public key.
3. Only for an initial invitation, choose **Activate account by invitation**
   before submitting the token. Set any required password before the device is created.
   Complete TOTP or email setup if requested. If Defguard rejects a weak
   password or an invalid code, correct it in the same session. Save any
   recovery codes privately.
4. Select one of the device's locations and save the profile. Create additional
   profiles from the same device as needed.
5. Use the saved profile in a routing rule. Start an interactive connection
   and complete the location MFA. For TOTP, enter a code manually or select
   an existing TOTP entry from OTP Manager for this sign-in.

**Refresh locations** updates an existing device. Enterprise instances are
also polled before each interactive start. Other instances require a fresh
configuration token for manual refresh. Throne checks the instance, account
and device identity before replacing the saved configuration. If a location
disappears, choose another explicitly.

## Latency and speed tests

Connect the Defguard profile as the main profile, then run a latency or
speed test from the profile list. Both tests use the active tunnel without
another MFA prompt. If the main profile is a chain or uses a group proxy,
select the main profile to measure the whole path. For a private network,
choose a latency URL and a simple download URL reachable through that location.

To check a group, include a second, disconnected Defguard location and an
ordinary proxy. Only the active location should receive the tunnel's results.
The other location keeps its previous measurements, and the ordinary proxy
is tested separately. Switching profiles during a measurement discards the
old connection's result. Scheduled tests never initiate Defguard sign-in.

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
- The helper does not modify or bypass the kill switch. If the current
  system policy blocks access to Edge before a connection starts, sign-in
  fails.
- The endpoint uses the server's AllowedIPs. A routing rule sending sites to
  a Defguard location resolves them through the location's advertised DNS
  servers over the same endpoint; without advertised servers it keeps the
  global remote DNS. This does not replace global DNS or install system
  routes.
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

Run these commands from the repository root with Go 1.27, the project build
dependencies and Qt 6 Test installed.

```sh
(cd core && go test -race ./internal/defguard)
cmake -S . -B build -DBUILD_TESTING=ON
cmake --build build --target defguard_device_test defguard_start_test
ctest --test-dir build -R '^defguard_' --output-on-failure
```

The Go suite uses local HTTPS mock servers for enrollment, error sanitization,
refresh, cookie handling, MFA, PSK validation, redirect rejection and multi-step
code/SSO exchanges. The Qt tests cover password checks, device names and identity,
pending activation, migration, selective backup and restore, refresh and removal,
MFA policy checks, WireGuard endpoints, route tags and detours, cancellation and
duplicate or foreign endpoint markers.
