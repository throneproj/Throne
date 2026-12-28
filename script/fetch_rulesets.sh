#!/bin/bash
# The built-in rule-sets of the route presets (throneproj/routeprofiles Profile_*). Throne passes them to the core as
# initial_path, so the first start of a preset does not depend on downloading them.
set -euo pipefail

DIR="${1:?usage: fetch_rulesets.sh <dir> [srslist.h]}"
LIST="${2:-build/srslist.h}"
NAMES=(
    geoip-cn geosite-cn geosite-geolocation-cn geosite-category-anticensorship geosite-gfw geosite-greatfire
    geoip-ir geosite-ir
    geoip-ru geosite-ru geosite-category-ru geosite-ru-available-only-inside geoip-ru-blocked geosite-ru-blocked
)

# The presets themselves: what "Download routing profile" adds when it cannot download them.
PROFILES=(
    Profile_China Bypass_China Proxy_China_Blocked
    Profile_Iran Bypass_Iran
    Profile_Russia Bypass_Russia Proxy_Russia_Blocked
)

mkdir -p "$DIR"
for name in "${NAMES[@]}"; do
    url=$(sed -n "s|.*{\"$name\", *\"\([^\"]*\)\"}.*|\1|p" "$LIST")
    [[ -n "$url" ]] || { echo "$name is not in $LIST" >&2; exit 1; }
    curl -fLsS --retry 3 -o "$DIR/$name.srs" "$url"
    [[ "$(head -c 3 "$DIR/$name.srs")" == SRS ]] || { echo "$name from $url is not a binary rule-set" >&2; exit 1; }
done
for name in "${PROFILES[@]}"; do
    url="https://raw.githubusercontent.com/throneproj/routeprofiles/profile/$name"
    curl -fLsS --retry 3 -o "$DIR/$name" "$url"
    [[ "$(head -c 9 "$DIR/$name")" == throne:// ]] || { echo "$url is not a route profile link" >&2; exit 1; }
done
