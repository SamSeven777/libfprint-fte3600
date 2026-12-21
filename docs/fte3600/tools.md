# Hardware tools

Use `scripts/fte3600-tool.sh` from the repository root:

| Command | Purpose |
| --- | --- |
| `info` | Collect ACPI, SPI and GPIO connection information |
| `check` | Check installed kernel and service prerequisites |
| `probe /dev/spidevB.C [firmware-directory]` | Identify the chip and report its driver profile and initialization result |
| `bench [cycles]` | Measure driver open/close time; defaults to three cycles |

## Build

Install the [build dependencies](install.md), then build the production tool:

```sh
meson setup build -Ddrivers=fte3600 -Dfte3600-test-backend=false \
  -Dgtk-examples=false -Ddoc=false -Dintrospection=false -Dinstalled-tests=false
meson compile -C build fte3600-tool
```

The tool runs against the built library directly. `probe` and `bench` require
the ABI 2 ACPI resource module and root access. `info` uses Bash, with Python 3
and ACPICA tools for ACPI decoding; run it as root to read protected tables.

## Identify a chip

```sh
sudo ./scripts/fte3600-tool.sh info
```

Find the sensor's `/dev/spidevB.C` path in the report. Substitute that path in
the command below; `/dev/spidev2.0` is an example. Close other sensor clients
and keep the sensor untouched during initialization. With fprintd running:

```sh
sudo systemctl stop fprintd.service
sudo ./scripts/fte3600-tool.sh probe /dev/spidev2.0
sudo systemctl start fprintd.service
```

`probe` uses the driver's chip detection and startup sequence, including reset,
firmware loading and calibration. It reports the driver profile, raw ID, chip
ID, geometry and initialization status. It produces text output without saving
images or templates.

Raw IDs and profiles can differ: FW9369 uses raw ID `0x9362`. On failed startup,
zero IDs mean the runtime may not have reached identification; `Identity
unconfirmed` marks an unresolved identity. Firmware and calibration errors are
reported separately. Share the full output when reporting a device, followed
by enrollment and verification results once initialization succeeds.

The optional firmware directory defaults to the driver's build-time
`fte3600-firmware-dir`. See [firmware setup](install.md#firmware).
For a custom build directory and firmware location:

```sh
sudo env FTE3600_BUILD_DIR=/absolute/path/to/build \
  ./scripts/fte3600-tool.sh probe /dev/spidev2.0 /path/to/firmware/fte3600
```

Exit codes: `0` for success, `1` for runtime/status/cleanup failure, and `2` for
invalid arguments or a missing executable. `bench` also accepts
`--cancel-open-ms=1..1000` for cancellation testing.

## FTE6600 initialization trial

The probe can use an independent startup FDT calibration for a verified
`ACPI\FTE6600` pair with raw and effective chip ID `0x9391`. Stop `fprintd`,
leave the sensor untouched, and substitute the SPI node printed by `check`:

```sh
sudo env FTE6600_OEM_FDT=1 FTE3600_CALIBRATION_TRACE=1 \
  ./scripts/fte3600-tool.sh probe /dev/spidev2.0
```

On the KUU LeBook II in [#18](https://github.com/SamSeven777/libfprint-fte3600/issues/18),
also set `FTE3600_LEBOOK_LOW10=1` to use its measured startup image layout.
On OneMix 4, start without the LeBook option so the raw image trace can
establish that machine's layout in the same capture mode. Compare only frames
with the mode and readiness acknowledgements present. Restore `fprintd` after
the probe. The probe reports
FDT measurements and timeouts first, then prints the image trace if startup
reaches image calibration.

This trial is based on OneMix 4 OEM 2.0.4.70 and LeBook II OEM 2.0.4.72.
In the KUU DLL, manual FDT mode setup is at RVA `0xd0d0`, the trigger at
`0xcfe4`, and baseline calibration at `0xc308`. The trial uses their FDT
register fields, manual and automatic trigger ordering, DAC target of 512,
and per-channel baseline margin of 30. It uses a bounded Linux search in place
of the two OEM search heuristics. It requires the FDT-ready bit before using
any sample. This FDT-only switch keeps the existing Linux C8 image stage.

To test startup with the FTE6600 OEM full-frame image mode as well, use
`FTE6600_OEM_IMAGE=1` in place of `FTE6600_OEM_FDT=1` and leave
`FTE3600_LEBOOK_LOW10` unset. The new switch includes the FDT trial. It
requires image mode 0 from the OEM OTP check and uses 40×200 transfers,
a 38×194 interior histogram, and a DAC target of 512. The C8 trace
table applies only to the C8 stage. See [Windows profile comparisons](windows-profiles.md).

### Enrollment and verification on the FTE6600 trial

After a successful probe, install the same trial build using the
[library and service instructions](install.md#library-and-service). Set
`FTE6600_OEM_IMAGE=1` in the running `fprintd` service environment. The
opt-in applies to the verified FTE6600 binding and uses the calibrated C4
setup to capture the reference and touched frames. The standard FTE3600
startup still applies on a FTE3600 binding.

On the KUU LeBook II, the trial completed enrollment and verification.
In repeated tests, the right index matched consistently. The left index
still produced intermittent no-match results on fully covered captures.
See the [LeBook II hardware report](https://github.com/SamSeven777/libfprint-fte3600/issues/18#issuecomment-7927644358).

For a temporary systemd drop-in that disappears at reboot:

```sh
sudo install -d /run/systemd/system/fprintd.service.d
printf '[Service]\nEnvironment=FTE6600_OEM_IMAGE=1\n' |
  sudo tee /run/systemd/system/fprintd.service.d/90-fte6600-trial.conf >/dev/null
sudo systemctl daemon-reload
sudo systemctl restart fprintd.service
fprintd-enroll -f right-index-finger
fprintd-verify -f right-index-finger
```

During enrollment, use a few nearby positions along the strip. Hold each
touch flat for about half a second. If verification reports that the touch
did not overlap the enrolled area, move slightly along the strip and retry.

To end the trial without rebooting, remove that drop-in, reload systemd, and
restart fprintd. If enrollment times out after the finger prompt, add
`Environment=FTE3600_DEBUG=1` and `Environment=G_MESSAGES_DEBUG=all` to
the same drop-in. Reload systemd, restart fprintd, and try enrollment once.
Report the command output and the text journal from that attempt
(`sudo journalctl -u fprintd.service -b --since '5 min ago' --no-pager`).
The driver trace records whether capture armed, observed a touch without
a UIO notification, or timed out. Fingerprint images and templates are
unnecessary for this report.

The opt-in `FTE6600_SETTLE_TOUCH=1` adds a 150 ms delay between
contact notification and image acquisition on the FTE6600 OEM trial.
Leave it unset for the standard trial. In the
[same-build comparison](https://github.com/SamSeven777/libfprint-fte3600/issues/18#issuecomment-7927336297),
both settings produced two matches with the same enrollment and a flat
half-second hold.

## FTE6600 full-image trial

For a OneMix 4 comparison, set `FTE6600_IMAGE_LOW12=1` in the environment
of the running `fprintd` service. The trial requires a verified
`ACPI\FTE6600` binding and raw and effective chip ID `0x9391`. It retains
bits 0–11 of each full-image word, as in the OEM Windows decoder, while
using the PR #11 acquisition sequence. Unset the variable to compare with
the default decoder. This trial does not apply to startup calibration.
The LeBook II low-10-bit startup probe also requires an `FTE6600` binding.

## Development

`tools/fte3600-tool.c` implements both compiled commands in
`build/tools/fte3600-tool`. The shell entry point contains the topology report
and delegates installation checks to `setup-fte3600.sh`.

`tools/fte3600-match-lab.c` is for matcher experiments;
`scripts/fte3600-pair.py` handles resource pairing and service permissions.
Run `scripts/check-fte3600.sh` for the software regression checks.
