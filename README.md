# FTE3600 support for libfprint

Linux SPI driver for FocalTech FTE3600 sensors, with BRISK enrollment,
persistent prints, verification and identification through libfprint/fprintd.

[Installation](docs/fte3600/install.md) · [Distribution packages](packaging/README.md) · [Hardware tools](docs/fte3600/tools.md) · [Contributing](CONTRIBUTING.md) ·
[Security](SECURITY.md)

Implemented profiles: FT9338, FT9348, FT9361, FT9536, FT9365, FT9368, FW9369
and FT9769. Tested devices and revisions are listed below.

## Branches and matching algorithms

`main` uses BRISK for enrollment, verification and identification. IPA matcher
sources and their standalone tests are maintained on
[`research/algorithms`](https://github.com/SamSeven777/libfprint-fte3600/tree/research/algorithms),
which is the starting point for algorithm experiments and comparisons.
The research branch retains the existing IPA core; IPA and BRISK fusion is
not yet integrated into the current driver's authentication flow.

`main` contains no IPA core, tests or build options. See
[contribution guidance](CONTRIBUTING.md) for branch use.
Fast open on `main` qualifies running FT9338, FT9348, FT9361 and FT9536 applications.
The [FW9369 development branch](https://github.com/SamSeven777/libfprint-fte3600/tree/feature/fw9369-fast-open) tries identity reuse after a healthy close,
with reset, live ID checks and full fresh calibration. It includes PR #13's
bounded recovery. FW9369 timing and hardware behavior await testing.
FT9361 timing was measured on the
One-Netbook A1. The other three fast-open profiles have synthetic coverage
and await hardware validation; see
[fast-open validation](docs/fte3600/fast-open-validation.md).

## Hardware reports

| Device | Sensor | Reported results |
| --- | --- | --- |
| One-Netbook A1 | FT9361 | Hardware-confirmed on this project's original test device. |
| GPD Pocket 3 (G1621-02) | FW9369, raw ID `0x9362` | Enrollment, repeated verification, S3 suspend/resume, and lock-screen unlock passed on `6efa376` ([report](https://github.com/SamSeven777/libfprint-fte3600/issues/2#issuecomment-6212129012)). The additional calibration-recovery fix in [#13](https://github.com/SamSeven777/libfprint-fte3600/pull/13) still needs hardware validation. |
| ASUS Vivobook X1605ZA (X1605ZAC) | FW9369, raw ID `0x9362` | Enrollment, verification, lock-screen unlock, and post-suspend verification passed on Arch Linux with `73ff9cd` ([#19](https://github.com/SamSeven777/libfprint-fte3600/issues/19)). |
| Medion Akoya E3224 | FW9369, raw ID `0x9362` | Startup, enrollment and verification passed on Fedora 44 with `73ff9cd` ([retest](https://github.com/SamSeven777/libfprint-fte3600/issues/1#issuecomment-7805251637)). |
| OneMix 4 | FT9769-class, chip `0x9391`, ACPI `FTE6600` | Re-enrollment and verification confirmed by the contributor in merged [#11](https://github.com/SamSeven777/libfprint-fte3600/pull/11). |
| ONEXPLAYER X2 Mini | FT9365, chip `0x9365` | Enrollment and unlock reported working with the contributor's downstream finger-lift fix. [#15](https://github.com/SamSeven777/libfprint-fte3600/pull/15) ports the fix to this driver; its follow-up release-timeout changes still need hardware validation. |

KUU LeBook II identifies as FT9769 (chip `0x9391`, ACPI `FTE6600`).
Startup calibration is still under investigation ([#18](https://github.com/SamSeven777/libfprint-fte3600/issues/18)).
Sixunited DNTU has a hardware compatibility report, without driver testing yet
([#14](https://github.com/SamSeven777/libfprint-fte3600/issues/14)).

Use the [hardware tool](docs/fte3600/tools.md) to identify a sensor and collect
a report. This driver supports SPI sensors.

## Requirements and licensing

The driver requires the ACPI reset/IRQ module in `kernel/fte3600`, distribution
spidev and the [firmware required by the chip](docs/fte3600/install.md#firmware).

Host code is LGPL-2.1-or-later; kernel glue is GPL-2.0-only. Existing copyright
and dependency notices apply. The independent driver uses the attributed
SamSeven777 BRISK implementation; [source origins](docs/fte3600/independent-source.json)
and the dependency's `COPYING` / `UPSTREAM.json` identify the inputs.

## Contributors

- [@FlightDan](https://github.com/FlightDan)
- [@solarkennedy](https://github.com/solarkennedy)
- [@ttamakijp](https://github.com/ttamakijp)
- [@iwansugiarto](https://github.com/iwansugiarto)
- [@Tuxman2](https://github.com/Tuxman2)
- [@Kriketo](https://github.com/Kriketo)
- [@Evaner5580](https://github.com/Evaner5580)
- [@shokerplz](https://github.com/shokerplz)
