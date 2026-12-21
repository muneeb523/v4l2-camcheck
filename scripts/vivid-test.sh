#!/bin/sh
# SPDX-License-Identifier: MIT
#
# End-to-end test against the kernel's virtual camera driver (vivid), no camera
# needed. Runs camcheck in single- and multi-planar mode on the formats vivid
# offers, checks the JSON output, and (if v4l2-ctl is installed) makes vivid
# drop frames to confirm camcheck reports a FAIL.
#
# Needs root for modprobe and a kernel built with CONFIG_VIDEO_VIVID=m
# (Debian/Ubuntu: package linux-modules-extra-$(uname -r)).
#
#   sudo CAMCHECK=./camcheck sh scripts/vivid-test.sh

set -eu

CAMCHECK=${CAMCHECK:-./camcheck}
FRAMES=${FRAMES:-20}
TMP=$(mktemp -d)
pass=0
fail=0

trap 'rm -rf "$TMP"; modprobe -r vivid 2>/dev/null || true' EXIT

find_vivid() {
	for n in /sys/class/video4linux/video*; do
		[ -e "$n/name" ] || continue
		case "$(cat "$n/name")" in
		vivid*) echo "/dev/$(basename "$n")"; return 0 ;;
		esac
	done
	return 1
}

ok() { pass=$((pass + 1)); echo "   ok    $*"; }
bad() { fail=$((fail + 1)); echo "   FAIL  $*"; }

run_mode() {
	mode=$1		# vivid: 1 = single-planar, 2 = multi-planar
	modprobe -r vivid 2>/dev/null || true
	modprobe vivid n_devs=1 node_types=0x1 multiplanar="$mode"
	sleep 1
	dev=$(find_vivid) || { echo "vivid capture node not found"; exit 1; }
	echo "== vivid multiplanar=$mode on $dev"

	"$CAMCHECK" -d "$dev" -l > "$TMP/formats"
	for fmt in YUYV GREY RGGB RG10 RG12 BA81; do
		if ! grep -q "^$fmt " "$TMP/formats"; then
			echo "   skip  $fmt (not offered)"
			continue
		fi
		# Must pass, and a healthy virtual stream must show no short frames.
		if "$CAMCHECK" -d "$dev" -f "$fmt" -s 640x480 -n "$FRAMES" -q > "$TMP/out" 2>&1 &&
		   grep -q "error-flagged, 0 short" "$TMP/out"; then
			ok "$fmt"
		else
			bad "$fmt"
			cat "$TMP/out"
		fi
	done

	if "$CAMCHECK" -d "$dev" -f YUYV -s 640x480 -n 5 -j > "$TMP/json" &&
	   python3 -m json.tool "$TMP/json" > /dev/null; then
		ok "JSON output parses"
	else
		bad "JSON output"
	fi

	# Negative test: camcheck must FAIL (exit 2) when frames are dropped.
	if command -v v4l2-ctl > /dev/null &&
	   v4l2-ctl -d "$dev" -l | grep -q percentage_of_dropped_buffers; then
		v4l2-ctl -d "$dev" --set-ctrl percentage_of_dropped_buffers=30
		set +e
		"$CAMCHECK" -d "$dev" -f YUYV -s 640x480 -n 60 -q > "$TMP/out" 2>&1
		rc=$?
		set -e
		v4l2-ctl -d "$dev" --set-ctrl percentage_of_dropped_buffers=0
		if [ "$rc" -eq 2 ] && grep -q "dropped" "$TMP/out"; then
			ok "dropped frames detected ($(grep '^frames' "$TMP/out"))"
		else
			bad "dropped frames not detected (exit $rc)"
			cat "$TMP/out"
		fi
	else
		echo "   skip  drop test (needs v4l2-ctl and vivid's drop control)"
	fi
}

run_mode 1
run_mode 2
echo "== $pass passed, $fail failed"
[ "$fail" -eq 0 ]
