#!/usr/bin/env bash
# Run in a desktop test session with grim and wf-recorder admitted for capture.
set -euo pipefail

monitors() { "${CTL:-enzimos-hyprctl}" -j monitors; }
check_record() {
    monitors | jq -ce --argjson expected "$1" '
        select(length > 0 and all(.[];
            has("directScanoutBlockedBy") and
            (((.directScanoutBlockedBy // []) | index("RECORD") != null) == $expected)
        )) | map([.name, .directScanoutBlockedBy])'
}

check_record false
timeout 5 grim -t ppm - >/dev/null
sleep 1
check_record false

first=$(monitors | jq -er '.[0].name')
last=$(monitors | jq -er '.[-1].name')
record() {
    wf-recorder -D -o "$1" -c rawvideo -m null -f pipe:1 >/dev/null &
    pid=$!
}
disconnect() {
    kill -KILL "$1"
    wait "$1" 2>/dev/null || true
}
trap 'for child in $(jobs -pr); do kill "$child" || true; done' EXIT

record "$last"
a=$pid
sleep 1
kill -0 "$a"
check_record true
record "$first"
b=$pid
sleep 1
kill -0 "$b"
check_record true
disconnect "$a"
sleep 1
check_record true
disconnect "$b"
sleep 1
check_record false
