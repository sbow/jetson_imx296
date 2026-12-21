#!/usr/bin/env bash
# Install (or remove) the IMX296 kernel module and device-tree overlay, and
# add a separate extlinux boot entry "imx296" that applies the overlay.
# The stock "primary" entry is never modified, so it stays a working fallback:
# pick it in the boot menu (HDMI or serial console, 30 s timeout).
#
#   make -C kernel && dt/build.sh       # build first, as your normal user
#   sudo setup/install.sh --default     # install and boot "imx296" by default (recommended)
#   sudo setup/install.sh               # install; "primary" stays the default
#   sudo setup/install.sh --remove      # undo everything, "primary" default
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

mode=install
make_default=0
for arg in "$@"; do
	case $arg in
	--remove) mode=remove ;;
	--default) make_default=1 ;;
	-h|--help) sed -n '2,13p' "$0"; exit 0 ;;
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
	if [ -f "$ko_dst" ]; then
		rm -f "$ko_dst"
		depmod -a "$kver"
		echo "removed $ko_dst"
	fi
	echo "done; reboot to return to the stock configuration"
	exit 0
fi

# --- install ---------------------------------------------------------------
[ -f "$dtbo_src" ] || { echo "missing $dtbo_src: run dt/build.sh" >&2; exit 1; }
[ -f "$ko_src" ] || { echo "missing $ko_src: run make -C kernel" >&2; exit 1; }
vm=$(modinfo -F vermagic "$ko_src" | awk '{print $1}')
[ "$vm" = "$kver" ] || { echo "module built for $vm, running $kver: rebuild" >&2; exit 1; }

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

install -D -m 0644 "$ko_src" "$ko_dst"
depmod -a "$kver"
echo "installed $ko_dst"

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
