# Tool reports

The raw reports behind the values in
[`../imx296_model.toml`](../imx296_model.toml). Each is the `--report` TOML of
one run, kept unedited. One table per camera (`[CAM0]`, `[CAM1]`), with
sub-tables per measurement; the keys are written by the tool and described
in its source file's header comment and in the learnings section named
below.

| File | Tool and arguments | Conditions | Learnings section |
|---|---|---|---|
| `expgain_2026-12-20.toml` | `imx296_expgain --report` | Still, lit indoor scene; 57 fps; driver with the black-level servo on | [Exposure, gain and control timing](../../../docs/learnings.md#exposure-gain-and-control-timing-imx296_expgain) |
| `expgain_servo_off_2026-12-20.toml` | `imx296_expgain --skip-latency --report` | Same scene and settings after a fresh boot; driver with the servo off and per-gain BLKLEVEL | same |
| `dark_2026-12-20.toml` | `imx296_dark --report` | Lens capped; sensors at 48-49 C; driver with the servo on | [Dark frames](../../../docs/learnings.md#dark-frames-imx296_dark) |
| `dark_driver_2026-12-20.toml` | `imx296_dark --driver-check --report` | Lens capped; driver with the servo off and per-gain BLKLEVEL | same |

Units, unless a key's name says otherwise: counts are 10-bit sensor values
(`word >> 6`), gains are in tenths of a dB (`gain_db10`) or dB (`db`),
exposures in lines or microseconds (`_us`), temperatures in Celsius (`_c`).

To add a report: run the tool with `--report`, copy the file here named
`<tool>_<what>_<date>.toml`, add a row above, and update the model and the
learnings from it.
