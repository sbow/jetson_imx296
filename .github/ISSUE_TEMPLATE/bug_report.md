---
name: Bug report
about: Something does not work as docs/install.md or the README says
labels: bug
---

**What happened, and what you expected**


**Hardware**
- Carrier and module (e.g. Orin Nano Super dev kit, P3768 + P3767-0005):
- Camera modules and ports (e.g. 2x CAM-IMX296Mono-GS on CAM0 and CAM1):

**Software** (paste the output)
```
cat /etc/nv_tegra_release
uname -r
git -C jetson_imx296 log -1 --oneline
dkms status
systemctl status nv_imx296-dkms.service --no-pager
```

**Driver and cameras** (paste the output)
```
sudo dmesg | grep -i -E "imx296|vi5|nvcsi" | tail -40
ls /proc/device-tree/tegra-camera-platform
build/imx296_info
```

**Steps to reproduce**


**Anything else** (`tools/imx296_capture_debug.sh` output for capture errors)
