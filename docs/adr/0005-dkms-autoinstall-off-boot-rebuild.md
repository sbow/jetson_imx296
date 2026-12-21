# 0005. DKMS with AUTOINSTALL off; rebuild at boot by a fingerprinting service

- **Status:** Accepted
- **Date:** 2026-12-21

## Context

`nv_imx296.ko` must match both the kernel and NVIDIA's prebuilt
`tegra-camera.ko` ([0001](0001-plug-into-tegra-camera-via-tegracam.md),
[0003](0003-conftest-stand-in-checked-before-build.md)). A copied module goes
stale after a kernel or JetPack update. DKMS's usual `AUTOINSTALL` path runs
from `/etc/kernel/postinst.d` when the kernel package installs, which on L4T
is a poor fit:

- the hooks run with `--exit-on-error`, so a failed build stops the hooks
  after it (extlinux and initrd updates);
- the hook can run before the new headers and NVIDIA's OOT modules are
  unpacked;
- it never runs when an update keeps the same `uname -r`.

## Decision

Package the module with DKMS (`kernel/dkms.conf`, `AUTOINSTALL="no"`, the
pre-build check as `PRE_BUILD`). `install.sh` installs the source to
`/usr/src/nv_imx296-1.0/`, builds once with `nv_imx296-dkms-sync --force`, and
enables `nv_imx296-dkms.service`. At boot the service runs
`nv_imx296-dkms-sync`, which fingerprints the kernel version, the DKMS
version, `sha256` of `tegra-camera.ko`, of NVIDIA's `Module.symvers` and of
the DKMS source files. If the module is installed and the fingerprint
unchanged it exits; otherwise it rebuilds with DKMS and loads the module. A
pre-build skip (exit 77) is logged and the service still succeeds.
`--no-dkms` keeps a plain copy for users without `dkms`.

## Consequences

- Updates that replace NVIDIA's modules without changing `uname -r` are
  caught.
- A failed build only leaves the cameras unavailable; it cannot break kernel
  package installation.
- On the first boot after an update the cameras appear a few seconds late
  (a rebuild and load took 5.5 s).
- The service has `ConditionPathExists=/proc/device-tree/tegra-camera-platform`,
  so it only runs on boots with a camera overlay (the `imx296` entry).
- Requires `apt install dkms`; `--no-dkms` installs must be rebuilt by hand.

## Evidence

- Commit `4ddeaeb` (verified: install, remove, reinstall; a reboot with the
  module removed rebuilt and loaded it; `ctest -L hw` passes).
- [install.md: Kernel and JetPack updates](../install.md#kernel-and-jetpack-updates).
- [`kernel/dkms.conf`](../../kernel/dkms.conf),
  [`setup/nv_imx296-dkms-sync`](../../setup/nv_imx296-dkms-sync),
  [`setup/nv_imx296-dkms.service`](../../setup/nv_imx296-dkms.service).
