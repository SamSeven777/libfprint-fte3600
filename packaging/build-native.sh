#!/usr/bin/env bash
# SPDX-License-Identifier: LGPL-2.1-or-later
set -euo pipefail
umask 022

if [ "$#" -ne 3 ]; then
  echo 'Usage: build-native.sh rpm|deb source-revision output-directory' >&2
  exit 2
fi
format=$1
revision=$2
[[ "$format" = rpm || "$format" = deb ]] && [[ "$revision" =~ ^[a-f0-9]{7,40}$ ]]
out=$(realpath -m "$3")
repo=$(cd "$(dirname "$0")/.." && pwd)
version=0.2.0
release=1.g${revision:0:7}
work=$(mktemp -d)
trap 'rm -r -- "$work"' EXIT
source /etc/os-release

meson setup "$work/build" "$repo" --buildtype=release --prefix=/usr \
  -Ddrivers=default -Dgtk-examples=false -Ddoc=false -Dintrospection=false
meson compile -C "$work/build" -j "${FTE3600_BUILD_JOBS:-4}"
meson test -C "$work/build" --no-rebuild --print-errorlogs \
  fte3600-device-session fte3600-linux-runtime fte3600-probe

stage=$work/stage
shared=$stage/usr/share/fte3600
lib=$stage/usr/lib/fte3600
kernel=$stage/usr/src/fte3600-0.2
mkdir -p "$out" "$lib" "$kernel"
install -m755 "$work/build/libfprint/libfprint-2.so.2.0.0" "$lib/"
ln -s libfprint-2.so.2.0.0 "$lib/libfprint-2.so.2"
install -Dm755 "$work/build/tools/fte3600-tool" "$stage/usr/bin/fte3600-tool"
patchelf --set-rpath /usr/lib/fte3600 "$stage/usr/bin/fte3600-tool"
install -Dm755 "$repo/scripts/install-firmware.sh" "$stage/usr/bin/fte3600-install-firmware"
install -Dm755 "$repo/scripts/fte3600-pair.py" "$stage/usr/libexec/fte3600-pair"
install -Dm644 "$repo/config/modprobe.d/fte3600-acpi-spidev.conf" \
  "$stage/usr/lib/modprobe.d/fte3600-acpi-spidev.conf"
install -Dm644 "$repo/config/udev/70-fte3600-acpi-spidev.rules" \
  "$stage/usr/lib/udev/rules.d/70-fte3600-acpi-spidev.rules"
install -Dm644 "$repo/config/udev/71-fte3600-acpi-spidev-selinux.rules" \
  "$shared/config/udev/71-fte3600-acpi-spidev-selinux.rules"
install -Dm644 "$repo/config/selinux/fte3600-acpi-spidev.cil" \
  "$shared/config/selinux/fte3600-acpi-spidev.cil"
install -Dm644 "$repo/packaging/fprintd-library.conf" \
  "$shared/config/systemd/20-fte3600-package.conf"
install -Dm755 "$repo/scripts/setup-fte3600.sh" "$shared/scripts/setup-fte3600.sh"
install -Dm755 "$repo/scripts/fte3600-device-allow.sh" "$shared/scripts/fte3600-device-allow.sh"
ln -s ../../../libexec/fte3600-pair "$shared/scripts/fte3600-pair.py"
install -m644 "$repo/kernel/fte3600/"{Makefile,dkms.conf,*.c,*.h} "$kernel/"
install -Dm644 "$repo/COPYING" "$stage/usr/share/doc/libfprint-fte3600/COPYING"
brisk=$repo/libfprint/drivers/fte3600/sam7-brisk
install -m644 "$brisk/COPYING" "$stage/usr/share/doc/libfprint-fte3600/COPYING-BRISK"
install -m644 "$brisk/UPSTREAM.json" "$stage/usr/share/doc/libfprint-fte3600/BRISK-UPSTREAM.json"
install -Dm644 "$repo/packaging/README.md" "$stage/usr/share/doc/libfprint-fte3600/README.md"
printf '%s\n' "$revision" > "$shared/source-revision"

if [ "$format" = rpm ]; then
  rpmbuild -bb "$repo/packaging/libfprint-fte3600.spec" \
    --define "_topdir $work/rpmbuild" --define "_rpmdir $out" \
    --define "package_version $version" --define "package_release $release" \
    --define "stage $stage"
else
  mkdir -p "$stage/DEBIAN" "$work/debian"
  cat > "$work/debian/control" <<'EOF'
Source: libfprint-fte3600

Package: libfprint-fte3600
Architecture: any
Description: FTE3600 SPI fingerprint support for fprintd
EOF
  depends=$(cd "$work" && dpkg-shlibdeps -O --ignore-missing-info -l"$lib" \
    "$lib/libfprint-2.so.2.0.0" "$stage/usr/bin/fte3600-tool")
  arch=$(dpkg --print-architecture)
  native_version=$version-$release+${ID}${VERSION_ID}
  cat > "$stage/DEBIAN/control" <<EOF
Package: libfprint-fte3600
Version: $native_version
Architecture: $arch
Maintainer: FTE3600 Linux contributors <93786755+SamSeven777@users.noreply.github.com>
Depends: fprintd, dkms, bash, kmod, python3, systemd, udev, ${depends#shlibs:Depends=}
Section: misc
Priority: optional
Description: FTE3600 SPI fingerprint support for fprintd
 An experimental libfprint build and ACPI reset and interrupt module.
EOF
  cat > "$stage/DEBIAN/prerm" <<'EOF'
#!/bin/sh
set -eu
if [ "$1" = remove ] && [ -e /var/lib/fte3600/package-activation ]; then
  /usr/share/fte3600/scripts/setup-fte3600.sh deactivate-package
fi
EOF
  chmod 755 "$stage/DEBIAN/prerm"
  dpkg-deb --root-owner-group --build "$stage" \
    "$out/libfprint-fte3600_${native_version}_${arch}.deb"
fi
