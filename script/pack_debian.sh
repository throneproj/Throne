#!/bin/bash
set -e

VERSION="$1"
ARCH="$2"
DIST="$(cd "$(dirname "$0")/../dist/linux" && pwd)"

# The Debian package of every library a packed ELF file links that the package does not carry. glibc's libraries come
# with the floor below, and the GTK theme plugin stays optional: Qt skips it where GTK is missing. A library this list
# lacks fails the packing instead of becoming an undeclared dependency.
deb_package() {
    case "$1" in
    ld-linux* | libc.so.* | libm.so.* | libdl.so.* | libpthread.so.* | librt.so.* | libresolv.so.* | libutil.so.*) ;;
    libgcc_s.so.1) echo "libgcc-s1 | libgcc1" ;;
    libstdc++.so.6) echo libstdc++6 ;;
    libz.so.1) echo zlib1g ;;
    libEGL.so.1) echo libegl1 ;;
    libGL.so.1) echo libgl1 ;;
    libGLX.so.0) echo libglx0 ;;
    libOpenGL.so.0) echo libopengl0 ;;
    libfontconfig.so.1) echo libfontconfig1 ;;
    libfreetype.so.6) echo libfreetype6 ;;
    libxkbcommon.so.0) echo libxkbcommon0 ;;
    libxkbcommon-x11.so.0) echo libxkbcommon-x11-0 ;;
    libX11.so.6) echo libx11-6 ;;
    libX11-xcb.so.1) echo libx11-xcb1 ;;
    libxcb*.so.*) echo "${1%%.so.*}${1##*.so.}" ;;
    libwayland-client.so.0) echo libwayland-client0 ;;
    libwayland-cursor.so.0) echo libwayland-cursor0 ;;
    libdbus-1.so.3) echo libdbus-1-3 ;;
    libglib-2.0.so.0 | libgthread-2.0.so.0) echo "libglib2.0-0 | libglib2.0-0t64" ;;
    *) return 1 ;;
    esac
}

DEPENDS="desktop-file-utils, ca-certificates"
declare -A listed=()
for lib in $( (find "linux-$ARCH" -type f ! -name Throne.debug ! -name libqgtk3.so -exec readelf -d -W {} + 2>/dev/null || true) \
    | sed -n 's/.*(NEEDED).*\[\(.*\)\]$/\1/p' | sort -u); do
    [ ! -e "linux-$ARCH/usr/lib/$lib" ] || continue
    pkg=$(deb_package "$lib") || { echo "No Debian package known for $lib: add it to deb_package in $0" >&2; exit 1; }
    [ -z "$pkg" ] || [ -n "${listed[$pkg]:-}" ] || { listed[$pkg]=1; DEPENDS+=", $pkg"; }
done

# No dpkg-shlibdeps here, so the glibc floor comes from the highest GLIBC_ symbol version any packed ELF file needs
# (readelf skips the rest): apt then refuses a system whose loader would reject them.
GLIBC_NEED=$( (find "linux-$ARCH" -type f ! -name Throne.debug -exec readelf -V -W {} + 2>/dev/null || true) \
    | { grep -o 'GLIBC_[0-9][0-9.]*' || true; } | sed 's/^GLIBC_//' | sort -Vu | tail -n1)
if [ -n "$GLIBC_NEED" ]; then
    DEPENDS="libc6 (>= $GLIBC_NEED), $DEPENDS"
fi

# Private staging dir so pack_release.sh can build every package concurrently.
PKG=$(mktemp -d)
trap 'rm -rf "$PKG"' EXIT
chmod 0755 "$PKG"

[ -x "linux-$ARCH/thronectl" ] || { echo "linux-$ARCH has no thronectl" >&2; exit 1; }
mkdir -p "$PKG/DEBIAN" "$PKG/opt" "$PKG/usr/bin" "$PKG/usr/lib/systemd/system" "$PKG/etc/throne"
cp -r "linux-$ARCH" "$PKG/opt/Throne"
rm -f "$PKG/opt/Throne/Throne.debug"
ln -s /opt/Throne/thronectl "$PKG/usr/bin/thronectl"

# headless service and web UI: shipped disabled, never enabled or started by the package
install -m 0644 "$DIST/throne.service" "$PKG/usr/lib/systemd/system/throne.service"
install -m 0644 "$DIST/throne-web.service" "$PKG/usr/lib/systemd/system/throne-web.service"
install -m 0644 "$DIST/throne.env" "$PKG/etc/throne/throne.env"
install -m 0644 "$DIST/throne-web.env" "$PKG/etc/throne/web.env"
printf '%s\n' /etc/throne/throne.env /etc/throne/web.env >"$PKG/DEBIAN/conffiles"

# basic
cat >"$PKG/DEBIAN/control" <<-EOF
Package: throne
Version: $VERSION
Architecture: $ARCH
Maintainer: Mahdi <Mahdi.zrei@gmail.com>
Depends: $DEPENDS
Description: Qt based cross-platform GUI proxy configuration manager (backend: sing-box)
EOF

# Maintainer scripts never fail the transaction, and touch systemd only when it is running (not in a chroot or container).
cat >"$PKG/DEBIAN/postinst" <<-'EOF'
#!/bin/sh
mkdir -p /usr/share/applications
cat >/usr/share/applications/Throne.desktop<<-END
[Desktop Entry]
Name=Throne
Comment=Qt based cross-platform GUI proxy configuration manager (backend: sing-box)
Exec=sh -c "PATH=/opt/Throne:\$PATH exec /opt/Throne/Throne -appdata"
Icon=/opt/Throne/Throne.png
Terminal=false
Type=Application
Categories=Network;Application;
StartupWMClass=Throne
END

update-desktop-database >/dev/null 2>&1 || true

# $2 is the previously configured version: set on upgrade, empty on a fresh install.
if [ "$1" = configure ] && [ -d /run/systemd/system ]; then
    systemctl daemon-reload >/dev/null 2>&1 || true
    if [ -n "$2" ]; then
        systemctl try-restart throne.service throne-web.service >/dev/null 2>&1 || true
    fi
fi
exit 0
EOF

# An upgrade keeps the services running on the old files until postinst restarts them.
cat >"$PKG/DEBIAN/prerm" <<-'EOF'
#!/bin/sh
if [ "$1" = remove ]; then
    if [ -d /run/systemd/system ]; then
        systemctl stop throne-web.service throne.service >/dev/null 2>&1 || true
    fi
    if command -v systemctl >/dev/null 2>&1; then
        systemctl --no-reload disable throne-web.service >/dev/null 2>&1 || true
        systemctl --no-reload disable throne.service >/dev/null 2>&1 || true
    fi
fi
exit 0
EOF

cat >"$PKG/DEBIAN/postrm" <<-'EOF'
#!/bin/sh
# postinst writes the launcher outside the package's file list, so it goes with the package.
if [ "$1" = remove ] || [ "$1" = purge ]; then
    rm -f /usr/share/applications/Throne.desktop
    command -v update-desktop-database >/dev/null 2>&1 && update-desktop-database >/dev/null 2>&1 || true
fi
if [ -d /run/systemd/system ]; then
    systemctl daemon-reload >/dev/null 2>&1 || true
fi
exit 0
EOF

chmod 0755 "$PKG/DEBIAN/postinst" "$PKG/DEBIAN/prerm" "$PKG/DEBIAN/postrm"

# desktop && PATH

# xz, not Ubuntu's zstd default: dpkg before Debian 12 (Debian 10/11, Raspberry Pi OS bullseye) cannot unpack zstd.
dpkg-deb -Zxz --root-owner-group --build "$PKG" "Throne-$VERSION-debian-$ARCH.deb"
