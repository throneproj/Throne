#!/bin/bash
set -e

source "$(dirname "$0")/go_core.sh"

test_core() {
    generate_core_proto
    go test "$@" ./... github.com/sagernet/sing-box/dns
}

with_patched_core test_core "$@"
