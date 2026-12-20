%global __provides_exclude_from ^/usr/lib/fte3600/.*$
%global __requires_exclude ^libfprint-2[.]so[.]2.*$
%global debug_package %{nil}
%global source_date_epoch_from_changelog 0
Name:           libfprint-fte3600
Version:        %{package_version}
Release:        %{package_release}%{?dist}
Summary:        FTE3600 SPI fingerprint support for fprintd
License:        LGPL-2.1-or-later AND GPL-2.0-only AND NIST-PD AND MIT
URL:            https://github.com/SamSeven777/libfprint-fte3600
Requires:       fprintd, dkms, bash, kmod, python3, systemd, systemd-udev
Requires:       policycoreutils

%description
Experimental libfprint build and ACPI reset and interrupt module for FocalTech SPI sensors.

%install
cp -a %{stage}/. %{buildroot}/

%preun
if [ "$1" -eq 0 ] && [ -e /var/lib/fte3600/package-activation ]; then
    /usr/share/fte3600/scripts/setup-fte3600.sh deactivate-package || exit $?
fi

%files
%{_bindir}/fte3600-tool
%{_bindir}/fte3600-install-firmware
%{_libexecdir}/fte3600-pair
/usr/lib/fte3600/
/usr/lib/modprobe.d/fte3600-acpi-spidev.conf
/usr/lib/udev/rules.d/70-fte3600-acpi-spidev.rules
%{_datadir}/fte3600/
/usr/src/fte3600-0.2/
%{_docdir}/libfprint-fte3600/
