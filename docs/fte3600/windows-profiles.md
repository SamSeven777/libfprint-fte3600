# Windows SPI acquisition references

The INF identifies which ACPI device Windows binds. The loaded DLL then
identifies the silicon and selects its acquisition sequence.

| ACPI hardware ID | Verified Windows reference | Acquisition comparison |
| --- | --- | --- |
| `FTE3600` | Microsoft Catalog package 2.0.3.102, DLL 1.0.0.3188. The 24H2 and 25H2 packages have identical INFs and loaded DLL sections. | The FT9361 path gets 64×80 pixels from a 5128-byte transfer. Pixel bytes start at offset 8 and are inverted. The same DLL also has a separate word-based `0x9391` path that uses `0x0ffc` in its frame decoder. |
| `FTE6600` | Microsoft Catalog and KUU LeBook II package 2.0.4.72, DLL 1.0.0.2953. OneMix 4 OEM package 2.0.4.70 has the same relevant `0x9391` sequences. | OEM startup calibrates FDT using four channel readings, then calibrates images from full `C4` frames. Its image decoder retains `0x0fff` before histogram scaling. |

Sources: [FTE3600 Catalog](https://www.catalog.update.microsoft.com/Search.aspx?q=ACPI%5CFTE3600),
[FTE6600 Catalog](https://www.catalog.update.microsoft.com/Search.aspx?q=FocalTech+Fingerprint+reader+ACPI%5CFTE6600),
[KUU drivers](https://kuu-tech.com/pages/system-and-drivers),
[One-Netbook drivers](https://www.one-netbook.com/general/index?configName=firmware-download).

## Corrections and validation

- **FTE3600 FT9348/FT9361 setup.** Linux wrote `0x30 = 0xbb`, read back
  the register, then continued with `0x22/0x23` regardless of its value.
  The extended setup now rejects a different readback before those writes.
  Existing firmware, A5/5A readiness checks, and one-byte pixel transfer
  remain the comparison baseline. Regression device: One-Netbook A1 FT9361.
- **FTE6600 startup.** The legacy Linux startup search took `C8` 40×25
  frames and used target 868 from the FTE3600 word protocol. The FTE6600
  reference takes a `C4` 40×200 transfer, with 40×196 visible pixels, and
  computes the histogram from the 38×194 interior using the low 12 bits
  divided by four. For OTP image mode 0, it starts at DAC 92 and searches
  for a median crossing at 512. The independent Linux trial uses a bounded
  search, the OEM mode-0 register settings, and verifies fresh frame
  readiness before reading the FIFO.
- **Alternate FTE6600 image mode.** The OEM reads the high nibble of OTP byte
  `0x13`. A value of 1 selects DAC 134, target 768, shorter integration, and
  sets `0x1812` bit 14. The trial rejects this mode. Enabling it needs a
  confirmed mode-1 unit and a staged test of scan readiness, especially
  given the subtraction-related scan stall reported on OneMix 4.
- **Shared FT93xx diagnostics.** The existing retained capture API may
  return success with a missing mode or ready acknowledgement. Its callers
  must inspect diagnostics. Tighten any shared navigation search separately,
  with hardware regression tests for FT9365 and the default OneMix 4 path.
  Keep the old acquisition API's diagnostic contract while verified clients
  migrate to strict capture.
- **Register readback diagnostics.** The shared register checker records the
  first mismatch but stops checking later writes. A future comparison should
  report expected and observed values for stable configuration registers.
  Strobes and asynchronously changing status should use their own checks.

Test the [FTE6600 probe](tools.md#fte6600-initialization-trial) separately
on LeBook II and OneMix 4. FTE6600 `0x9391` support in the development probe
does not imply that a shipped `FTE3600 / 0x9391` combination has been tested.
