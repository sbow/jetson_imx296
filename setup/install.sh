#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
#
# Install (or remove) the IMX296 kernel module and device-tree overlay, and
# add a separate extlinux boot entry "imx296" that applies the overlay.
# The stock "primary" entry is never modified, so it stays a working fallback:
# pick it in the boot menu (HDMI or serial console, 30 s timeout).
#
#   dt/build.sh                         # build the overlay first, as your normal user
#   sudo setup/install.sh --default     # install and boot "imx296" by default (recommended)
#   sudo setup/install.sh               # install; "primary" stays the default
#   sudo setup/install.sh --remove      # undo everything, "primary" default
#   setup/install.sh --help             # this text
#
# The module is built and installed with DKMS (apt install dkms), and
# nv_imx296-dkms.service rebuilds it at boot after kernel or JetPack updates.
# --no-dkms copies a module built with `make -C kernel` instead; it then has
# to be rebuilt by hand after every update.
#
# See docs/install.md for what each step does and how to verify it.
set -euo pipefail

repo=$(cd "$(dirname "$0")/.." && pwd)
kver=$(uname -r)
label=imx296
conf=/boot/extlinux/extlinux.conf
backup=/boot/extlinux/extlinux.conf.imx296-backup
dtbo_name=tegra234-p3767-camera-p3768-imx296-dual.dtbo
dtbo_src=$repo/dt/$dtbo_name
dtbo_dst=/boot/$dtbo_name
ko_src=$repo/kernel/nv_imx296.ko
ko_dir=/lib/modules/$kver/updates/drivers/media/i2c
ko_dst=$ko_dir/nv_imx296.ko
dkms_name=nv_imx296
dkms_ver=$(sed -n 's/^PACKAGE_VERSION="\(.*\)"/\1/p' "$repo/kernel/dkms.conf")
dkms_src=/usr/src/$dkms_name-$dkms_ver
sync_dst=/usr/local/sbin/nv_imx296-dkms-sync
unit=nv_imx296-dkms.service
unit_dst=/etc/systemd/system/$unit

mode=install
make_default=0
use_dkms=1
for arg in "$@"; do
	case $arg in
	--remove) mode=remove ;;
	--default) make_default=1 ;;
	--no-dkms) use_dkms=0 ;;
	-h|--help) sed -n '4,20p' "$0"; exit 0 ;;
	*) echo "unknown option: $arg" >&2; exit 2 ;;
	esac
done

[ "$(id -u)" -eq 0 ] || { echo "run with sudo" >&2; exit 1; }

# Print the extlinux.conf with the "imx296" entry removed, along with the
# blank line that install puts before it. An entry runs from its LABEL line to
# the next LABEL line or a blank/comment line.
strip_entry() {
	awk -v l="$label" '
		/^LABEL[ \t]/ { skip = ($2 == l); if (skip) hb = 0 }
		skip && (/^[ \t]*$/ || /^#/) { skip = 0 }
		skip { next }
		/^[ \t]*$/ { if (hb) print hbl; hb = 1; hbl = $0; next }
		{ if (hb) { print hbl; hb = 0 } print }
		END { if (hb) print hbl }' "$conf"
}

set_default() {
	sed -i "s/^DEFAULT .*/DEFAULT $1/" "$conf"
}

# Remove the DKMS package, its source, the boot service and its state.
remove_dkms() {
	if [ -f "$unit_dst" ]; then
		systemctl disable "$unit" >/dev/null 2>&1 || true
		rm -f "$unit_dst"
		systemctl daemon-reload
		echo "removed $unit"
	fi
	rm -f "$sync_dst"
	# No `| grep -q`: under pipefail an early grep exit can fail with SIGPIPE.
	if command -v dkms >/dev/null && [ -n "$(dkms status -m "$dkms_name" 2>/dev/null)" ]; then
		for v in $(dkms status -m "$dkms_name" | sed -n 's|^[^/]*/\([^,:]*\).*|\1|p' | sort -u); do
			dkms remove -m "$dkms_name" -v "$v" --all >/dev/null && echo "removed DKMS $dkms_name/$v"
		done
	fi
	rm -rf /usr/src/"$dkms_name"-* /var/lib/"$dkms_name"
}

# Remove the module copied by --no-dkms.
remove_copy() {
	if [ -f "$ko_dst" ]; then
		rm -f "$ko_dst"
		echo "removed $ko_dst"
	fi
}

if [ "$mode" = remove ]; then
	if grep -q "^LABEL $label\$" "$conf"; then
		tmp=$(mktemp)
		strip_entry > "$tmp"
		cat "$tmp" > "$conf"
		rm -f "$tmp"
		echo "removed boot entry '$label'"
	fi
	set_default primary
	echo "DEFAULT primary"
	rm -f "$dtbo_dst" && echo "removed $dtbo_dst"
	remove_dkms
	remove_copy
	depmod -a "$kver"
	echo "done; reboot to return to the stock configuration"
	exit 0
fi

# --- install ---------------------------------------------------------------
[ -f "$dtbo_src" ] || { echo "missing $dtbo_src: run dt/build.sh" >&2; exit 1; }
if [ "$use_dkms" -eq 1 ]; then
	command -v dkms >/dev/null || {
		echo "dkms is not installed: sudo apt install dkms (or use --no-dkms)" >&2
		exit 1
	}
	"$repo/kernel/dkms-prebuild.sh" "$kver" || exit 1
else
	[ -f "$ko_src" ] || { echo "missing $ko_src: run make -C kernel" >&2; exit 1; }
	vm=$(modinfo -F vermagic "$ko_src" | awk '{print $1}')
	[ "$vm" = "$kver" ] || { echo "module built for $vm, running $kver: rebuild" >&2; exit 1; }
fi

dtbs=(/boot/dtb/kernel_*.dtb)
[ ${#dtbs[@]} -eq 1 ] && [ -f "${dtbs[0]}" ] || {
	echo "expected exactly one /boot/dtb/kernel_*.dtb, found: ${dtbs[*]}" >&2
	exit 1
}
fdt=${dtbs[0]}

grep -q '^LABEL primary$' "$conf" || { echo "no 'LABEL primary' in $conf" >&2; exit 1; }

# Check the overlay applies to the base device tree before touching /boot.
fdtoverlay -i "$fdt" -o /dev/null "$dtbo_src" ||
	{ echo "overlay does not apply to $fdt" >&2; exit 1; }

if [ "$use_dkms" -eq 1 ]; then
	remove_copy
	remove_dkms >/dev/null
	mkdir -p "$dkms_src/include/nvidia"
	for f in Makefile dkms.conf dkms-prebuild.sh nv_imx296.c imx296_mode_tbls.h imx296_timing.h; do
		install -m 0644 "$repo/kernel/$f" "$dkms_src/$f"
	done
	chmod 0755 "$dkms_src/dkms-prebuild.sh"
	install -m 0644 "$repo/kernel/include/nvidia/conftest.h" "$dkms_src/include/nvidia/"
	dkms add -m "$dkms_name" -v "$dkms_ver" >/dev/null
	echo "added DKMS $dkms_name/$dkms_ver ($dkms_src)"
	install -m 0755 "$repo/setup/nv_imx296-dkms-sync" "$sync_dst"
	"$sync_dst" --force || { echo "DKMS build failed; nothing else changed in /boot" >&2; exit 1; }
	install -m 0644 "$repo/setup/$unit" "$unit_dst"
	systemctl daemon-reload
	systemctl enable "$unit" >/dev/null 2>&1
	echo "enabled $unit (rebuilds the module at boot after kernel or JetPack updates)"
	modinfo -n "$dkms_name"
else
	remove_dkms
	install -D -m 0644 "$ko_src" "$ko_dst"
	depmod -a "$kver"
	echo "installed $ko_dst"
fi

install -m 0644 "$dtbo_src" "$dtbo_dst"
echo "installed $dtbo_dst"

[ -f "$backup" ] || { cp -p "$conf" "$backup"; echo "saved $backup"; }

# New entry = the primary entry's LINUX/INITRD/APPEND, plus FDT and OVERLAYS.
primary=$(awk '
	/^LABEL[ \t]/ { inp = ($2 == "primary"); next }
	inp && (/^[ \t]*$/ || /^#/) { inp = 0 }
	inp && $1 ~ /^(LINUX|INITRD|APPEND)$/ { sub(/^[ \t]+/, ""); print }' "$conf")
entry=$(printf 'LABEL %s\n      MENU LABEL IMX296 cameras (Inno-Maker CAM-IMX296Mono-GS dual)\n' "$label"
	while IFS= read -r line; do
		case $line in
		LINUX*) printf '      %s\n      FDT %s\n' "$line" "$fdt" ;;
		*) printf '      %s\n' "$line" ;;
		esac
	done <<<"$primary"
	printf '      OVERLAYS %s\n' "$dtbo_dst")

tmp=$(mktemp)
strip_entry > "$tmp"
# Insert the new entry right after the primary entry (before the first blank
# line or comment that follows it).
awk -v entry="$entry" '
	/^LABEL[ \t]/ { inp = ($2 == "primary") }
	inp && !done && (/^[ \t]*$/ || /^#/) { print ""; print entry; done = 1; inp = 0 }
	{ print }
	END { if (!done) { print ""; print entry } }' "$tmp" > "$tmp.new"
cat "$tmp.new" > "$conf"
rm -f "$tmp" "$tmp.new"
echo "added boot entry '$label'"

if [ "$make_default" -eq 1 ]; then
	set_default "$label"
	echo "DEFAULT $label (pick 'primary kernel' in the boot menu to fall back)"
else
	echo "DEFAULT unchanged: pick '$label' in the boot menu, or rerun with --default"
fi
echo
sed -n "/^LABEL $label\$/,/OVERLAYS/p" "$conf"
echo
echo "done; reboot to apply"
