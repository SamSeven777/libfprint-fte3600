# Distribution packages

## Fedora and Debian-family binaries

Use the x86-64 asset for your distribution and release from the
[GitHub releases](https://github.com/SamSeven777/libfprint-fte3600/releases).
The RPM and DEB use the distribution's `fprintd` and ship a private libfprint
for that service. The system libfprint package stays installed. DKMS builds
the ACPI module for the running kernel and future kernels with matching headers.

If you previously installed from source, follow the
[source uninstall instructions](../docs/fte3600/install.md#troubleshooting-and-removal)
including reinstalling the distribution libfprint before installing this package.
Keep password authentication available. Secure Boot requires a module signed
with a key your machine trusts.

On Fedora:

```sh
sudo dnf install "kernel-devel-$(uname -r)" policycoreutils ./downloaded-package.rpm
```

On Debian or Ubuntu:

```sh
sudo apt install "linux-headers-$(uname -r)" ./downloaded-package.deb
```

On Debian or Ubuntu systems using SELinux, also install `policycoreutils`.

After installing, build the module and reboot to apply the spidev buffer setting:

```sh
sudo /usr/share/fte3600/scripts/setup-fte3600.sh prepare-package
sudo reboot
```

After reboot, run `sudo /usr/share/fte3600/scripts/setup-fte3600.sh check` to
find the SPI device. Install chip firmware if required
([`fte3600-install-firmware`](../docs/fte3600/install.md#firmware)), then activate the
private library and the service's device permissions:

```sh
sudo /usr/share/fte3600/scripts/setup-fte3600.sh activate-package
fprintd-enroll
fprintd-verify
```

To roll back, run the commands for your distribution. Deactivation removes the
service override, device permissions, scoped SELinux policy when present, and
DKMS registration. It preserves enrolled prints and firmware. Reboot if a module
or its options remain loaded.

```sh
sudo /usr/share/fte3600/scripts/setup-fte3600.sh deactivate-package
# Fedora
sudo dnf remove libfprint-fte3600
# Debian or Ubuntu
sudo apt remove libfprint-fte3600
```

The [hardware reports](../README.md#hardware-reports) identify the systems and
driver revisions tested on physical hardware. Package install tests and hardware
verification are tracked separately in the release notes.

### Building the RPM or DEB

Use a build environment matching the target distribution. Install the
[source-build dependencies](../docs/fte3600/install.md), Cairo and umockdev
development packages, OpenSSL and Pixman development packages, and `patchelf`.
For RPMs, also install `rpm-build`. For DEBs, install `dpkg-dev`.
From a clean checkout run the following with the driver source revision
recorded in the release notes:

```sh
./packaging/build-native.sh rpm "$(git rev-parse HEAD)" /path/to/output
# Use deb instead of rpm on Debian or Ubuntu.
```

## Arch Linux

To install the release asset on x86-64, install headers matching your kernel
and run `sudo pacman -U ./downloaded-package.pkg.tar.zst`. Then follow the
post-reboot steps below. The Arch package replaces the distribution libfprint
through pacman.

Install `base-devel`, Git, and headers matching your kernel (`linux-headers`,
`linux-lts-headers`, or the equivalent for your kernel). Then:

```sh
git clone https://github.com/SamSeven777/libfprint-fte3600.git
cd libfprint-fte3600/packaging/arch
makepkg -si
sudo pacman -S fprintd
```

The package fetches the main branch, replaces `libfprint`, and installs the
DKMS module, pairing rules and `fte3600-tool`. DKMS builds for kernels with
installed headers. Reboot to load the module and apply the SPI buffer setting.

After reboot:

```sh
sudo fte3600-device-allow --install
sudo fte3600-tool probe /dev/spidevB.C
```

Replace `/dev/spidevB.C` with the sensor's device path. Stop fprintd before
probing if it is using the device. Install any required firmware with
`fte3600-install-firmware --help` as described in the
[installation guide](../docs/fte3600/install.md#firmware), then:

```sh
sudo systemctl restart fprintd.service
fprintd-enroll
fprintd-verify
```

To return to the distribution library, remove the custom package and install
`libfprint`. Remove the generated fprintd drop-in with
`sudo fte3600-device-allow --remove` before removing this package.

## NixOS

Import `packaging/nixos` from a checkout into your system configuration. Keep
the entire checkout available because the module builds its source tree.
For example, with the repository at `/etc/nixos/libfprint-fte3600`:

```nix
{
  imports = [ ./libfprint-fte3600/packaging/nixos ];
  hardware.fte3600 = {
    enable = true;
    devices = [ "FTE3600:01" ];
  };
}
```

Set `devices` to your ACPI instance (`FTE3600:00`, `FTE3600:01`, or
`FTE6600:00`, for example). Inspect `/sys/bus/acpi/devices/` or run the
checkout's `scripts/fte3600-tool.sh info` to find it.

The module builds against `boot.kernelPackages.kernel`, enables spidev with a
65536-byte buffer, installs pairing rules, and rebuilds fprintd against this
libfprint. fprintd receives access to the named sensor's SPI/GPIO/IRQ aliases.
The selected libfprint build includes the FTE3600 driver. Configure other
readers separately if needed. PAM follows the standard NixOS fprintd options.

```sh
sudo nixos-rebuild build
sudo nixos-rebuild switch
sudo reboot
```

The default firmware directory is `/var/lib/fte3600`. For chips
requiring firmware, extract the files using `scripts/install-firmware.sh`
with `--destdir /var/lib`. Alternatively set:

```nix
hardware.fte3600.firmwareDirectory = "${myFirmwarePackage}/lib/firmware/fte3600";
```

FT9365, FW9369 and FT9769 use no external payload in these backends.
After reboot, run `sudo fte3600-tool probe /dev/spidevB.C` with the actual
sensor path, followed by `fprintd-enroll` and `fprintd-verify`.

Pin the checkout to a tested commit for reproducible deployments. If the NixOS
configuration itself is a Git-backed flake, include the imported checkout in
its tracked source or use a pinned non-flake source input. Disable
`hardware.fte3600.enable` and rebuild to remove this integration.
