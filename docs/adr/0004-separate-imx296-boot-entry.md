# 0004. Separate imx296 extlinux boot entry; primary untouched; exact --remove; --default recommended

- **Status:** Accepted
- **Date:** 2026-12-20

## Context

The camera overlay changes the boot device tree. On this board
`extlinux.conf` has no `FDT` or `OVERLAYS` line, so UEFI supplies the device
tree. A broken overlay or entry must not leave the board unbootable, and
uninstalling must return it to stock.

## Decision

`setup/install.sh` adds a new entry, `LABEL imx296`, built from the `primary`
entry's `LINUX`, `INITRD` and `APPEND` lines plus `FDT` (the single
`/boot/dtb/kernel_*.dtb`) and `OVERLAYS` (our `.dtbo`), the same form
`jetson-io` uses. It is inserted right after `primary`, which is never
modified. Before touching `/boot` the script checks: the module build or
pre-build check, exactly one base DTB, a `LABEL primary`, and that the
overlay applies with `fdtoverlay`. It saves `extlinux.conf` once as
`extlinux.conf.imx296-backup`. Re-running replaces the entry instead of adding
a second one.

`--remove` strips exactly the `imx296` entry plus the blank line install put
before it, sets `DEFAULT primary`, and removes the overlay and the module.
`--default` (set `DEFAULT imx296`) is the recommended install, because
otherwise `imx296` has to be picked in the boot menu at every boot.

## Consequences

- Falling back is one menu choice ("primary kernel"), but needs a monitor
  and keyboard or the serial console within the 30 s menu timeout.
- The stock entry keeps booting with no camera nodes, so the
  [DKMS service](0005-dkms-autoinstall-off-boot-rebuild.md) does nothing there.
- `--remove` always sets `DEFAULT primary`; a different pre-install default
  is not restored (the backup file stays in `/boot/extlinux/`).
- `/dev/videoN` numbering differs between the two entries
  ([0010](0010-find-cameras-by-name-and-mux-port.md)).

## Evidence

- Commits `ba460a2` (script; `--remove` byte-for-byte on a copy), `14922cd`
  (on the real `/boot`: `--remove` left `extlinux.conf` byte-identical to the
  backup, reboot came up stock; `--default` reinstall booted the cameras with
  no menu input; `--default` recommended), `4ddeaeb` (re-verified with DKMS).
- [install.md, step 3](../install.md#3-install-the-module-and-the-boot-entry-root-then-reboot).
- [Learnings: Board and device tree](../learnings.md#board-and-device-tree)
  (UEFI-supplied device tree).
- [`setup/install.sh`](../../setup/install.sh).
