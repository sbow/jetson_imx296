#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Plot characterization reports from data/imx296/reports into docs/images.

    python3 tools/plots/plot_reports.py     (needs matplotlib)

Black level against gain (servo on, servo off, and the driver's compensation)
and temporal noise against gain, for both cameras, from the imx296_dark
reports; gain error against the setting from the imx296_expgain report.
"""
import pathlib
import tomllib

import matplotlib

matplotlib.use("Agg")
import matplotlib.pyplot as plt  # noqa: E402

ROOT = pathlib.Path(__file__).resolve().parents[2]
REPORTS = ROOT / "data" / "imx296" / "reports"
OUT = ROOT / "docs" / "images"
CAMS = ("CAM0", "CAM1")
STYLE = {"CAM0": "-", "CAM1": "--"}
BLK256_SHIFT = 196.0  # BLKLEVEL 0x100 vs 0x3c reads 255.90 vs 59.90 counts


def load(name):
    with open(REPORTS / name, "rb") as f:
        return tomllib.load(f)


def sweep(cam, key, shift_key=None):
    """{gain_db: stats} from a gain-sweep table; the BLKLEVEL 0x100 redo
    replaces clipped points, shifted back to the 60-count scale."""
    pts = {int(k[1:]) / 10: dict(v) for k, v in cam[key].items()}
    if shift_key and shift_key in cam:
        for k, v in cam[shift_key].items():
            v = dict(v)
            v["mean"] -= BLK256_SHIFT
            pts[int(k[1:]) / 10] = v
    return dict(sorted(pts.items()))


def plot_black(dark, driver):
    fig, ax = plt.subplots(figsize=(7, 4.2))
    for cam in CAMS:
        on = sweep(dark[cam], "gain_sweep", "gain_sweep_blk256")
        off = sweep(dark[cam], "gain_sweep_auto_off", "gain_sweep_auto_off_blk256")
        drv = {int(k[1:]) / 10: v["median"] for k, v in driver[cam]["driver"].items()
               if k.startswith("g")}
        ls = STYLE[cam]
        ax.plot(list(on), [v["mean"] for v in on.values()], ls, color="tab:orange",
                label=f"{cam} servo on (64-frame mean)")
        ax.plot(list(off), [v["mean"] for v in off.values()], ls, color="tab:blue",
                label=f"{cam} servo off, fixed BLKLEVEL")
        ax.plot(list(drv), list(drv.values()), ls, color="tab:green", marker=".",
                label=f"{cam} driver: servo off, BLKLEVEL follows gain (median)")
    ax.set_xlabel("analogue gain (dB)")
    ax.set_ylabel("black level (10-bit counts)")
    ax.set_title("IMX296LL black level vs gain, lens capped, 48-49 C")
    ax.grid(alpha=0.3)
    ax.legend(fontsize=7)
    fig.tight_layout()
    fig.savefig(OUT / "black_level_vs_gain.png", dpi=110)


def plot_noise(dark):
    fig, ax = plt.subplots(figsize=(7, 4.2))
    for cam in CAMS:
        off = sweep(dark[cam], "gain_sweep_auto_off", "gain_sweep_auto_off_blk256")
        g = list(off)
        ax.semilogy(g, [v["noise"] for v in off.values()], STYLE[cam], color="tab:blue",
                    label=f"{cam} temporal noise per pixel")
        ax.semilogy(g, [v["noise_row"] for v in off.values()], STYLE[cam], color="tab:red",
                    label=f"{cam} row-correlated part")
        ax.semilogy(g, [v["dsnu"] for v in off.values()], STYLE[cam], color="tab:gray",
                    label=f"{cam} DSNU (fixed pattern)")
    ax.set_xlabel("analogue gain (dB)")
    ax.set_ylabel("sd (10-bit counts)")
    ax.set_title("IMX296LL dark noise vs gain, 1-line exposure, servo off")
    ax.grid(alpha=0.3, which="both")
    ax.legend(fontsize=7)
    fig.tight_layout()
    fig.savefig(OUT / "dark_noise_vs_gain.png", dpi=110)


def plot_gain(expgain):
    fig, ax = plt.subplots(figsize=(7, 3.6))
    for cam in CAMS:
        pts = [(int(k[1:]) / 10, v["error_db"]) for k, v in expgain[cam]["gain"].items()
               if k.startswith("g") and v.get("valid")]
        pts.sort()
        ax.plot([p[0] for p in pts], [p[1] for p in pts], STYLE[cam], marker="o",
                label=f"{cam} (points with clipping removed)")
    ax.axhline(0, color="black", lw=0.8)
    ax.set_xlabel("gain setting (dB)")
    ax.set_ylabel("measured - set (dB)")
    ax.set_title("IMX296LL gain accuracy, 3 dB steps chained from 0 dB")
    ax.grid(alpha=0.3)
    ax.legend(fontsize=8)
    fig.tight_layout()
    fig.savefig(OUT / "gain_error.png", dpi=110)


def main():
    OUT.mkdir(parents=True, exist_ok=True)
    dark = load("dark_2026-12-20.toml")
    plot_black(dark, load("dark_driver_2026-12-20.toml"))
    plot_noise(dark)
    plot_gain(load("expgain_servo_off_2026-12-20.toml"))
    print("wrote", ", ".join(sorted(p.name for p in OUT.glob("*.png"))))


if __name__ == "__main__":
    main()
