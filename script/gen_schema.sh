#!/bin/bash
# Regenerates res/schema/sing-box.json from the sing-box version pinned in core/go.mod.
# Run it after bumping that pin, otherwise the JSON editors validate against a stale schema.
set -e

source "$(dirname "$0")/go_core.sh"
TAGS="$CORE_DESKTOP_TAGS,with_naive_outbound"
[[ "$(go env GOOS)" == "windows" ]] && TAGS+=",with_purego"

cd "$(dirname "$0")/.."
OUT="$PWD/res/schema/sing-box.json"

pushd core
go run -ldflags=-checklinkname=0 -tags "$TAGS" ./cmd/schemagen -o "$OUT"
popd

echo "wrote $OUT"
