# SPDX-License-Identifier: GPL-2.0-or-later
# For Fedora, also in COPR. It holds the source of the module, which DKMS builds
# on the user's computer (packaging/README.md).
Name:           ruxone-c-dkms
Version:        0.2.0
Release:        1%{?dist}
Summary:        Kernel module for the Xbox Wireless Adapter, built by DKMS
License:        GPL-2.0-or-later
URL:            https://github.com/ruxone-dev/ruxone-c
Source0:        ruxone-c-%{version}.tar.gz
BuildArch:      noarch

BuildRequires:  make
Requires:       bash
Requires:       bsdtar
Requires:       coreutils
Requires:       curl
Requires:       dkms
Requires:       sed
Recommends:     ruxoned
Conflicts:      ruxone-dkms
Conflicts:      ruxone-us
# akmod-xone and kmod-xone provide this name.
Conflicts:      xone-kmod
Conflicts:      xone-dkms
Conflicts:      xonedo-dkms
Conflicts:      xow

%global tree %{_usrsrc}/ruxone-c-%{version}

%description
ruxone-c drives Microsoft's Xbox Wireless receivers and the controllers that
connect to them. DKMS builds the module on this computer, and again for each new
kernel.

It needs an up-to-date Linux 6.18 or 7.0, or a newer one.

The receiver needs firmware from Microsoft, which this package does not contain.
To accept Microsoft's Terms of Use and download it, run
sudo ruxone-c-fetch-firmware --accept-terms
https://www.microsoft.com/en-us/legal/terms-of-use

%prep
%autosetup -n ruxone-c-%{version}

%build
# DKMS does it, on the user's computer.

%install
%make_install

# Before this version's files go, also in an update: DKMS cannot remove a
# version without its source. The new package builds the module in %%posttrans,
# which comes later, so this works for a new release of the same version, too.
%preun
dkms remove ruxone-c/%{version} --all >/dev/null 2>&1 || :

# Not in %%post: the kernel headers can be installed after this package. No
# failure here may fail the transaction, so each one is told.
%posttrans
if dkms status -m ruxone-c -v %{version} 2>/dev/null | grep -q .; then
  # Left by an installation from source.
  dkms remove ruxone-c/%{version} --all >/dev/null 2>&1 || :
fi
dkms add ruxone-c/%{version} >/dev/null || :
installed=no
for dir in /lib/modules/*/; do
  kernel=${dir%%/}
  kernel=${kernel##*/}
  # Of the kernels that do not fit, kernel-check.sh gives the reason.
  %{tree}/kernel-check.sh "$kernel" >/dev/null 2>&1 || continue
  if dkms install ruxone-c/%{version} -k "$kernel" --force >/dev/null; then
    echo "ruxone-c: installed for kernel $kernel"
    installed=yes
  else
    echo "ruxone-c: could not be built for kernel $kernel. The reason is in"
    echo "  %{_sharedstatedir}/dkms/ruxone-c/%{version}/build/make.log"
  fi
done
%{tree}/kernel-check.sh --all 2>&1 | grep -v ' can be built\.$' || :
if ! ls %{_prefix}/lib/firmware/xone_dongle_*.bin >/dev/null 2>&1; then
  echo 'The receiver needs firmware from Microsoft. To accept the terms'
  echo 'https://www.microsoft.com/en-us/legal/terms-of-use and download it, run'
  echo '  sudo ruxone-c-fetch-firmware --accept-terms'
fi
if mokutil --sb-state 2>/dev/null | grep -q 'SecureBoot enabled'; then
  echo 'Secure Boot is on: the kernel loads the module only after you enroll the'
  echo 'certificate of DKMS once. Run this, restart and confirm:'
  echo '  sudo mokutil --import %{_sharedstatedir}/dkms/mok.pub'
fi
if [ "$installed" = yes ]; then
  echo 'ruxone-c: restart the computer to use this version.'
else
  echo 'ruxone-c: WARNING: no installed kernel has the driver now, not in an older version'
  echo '  either. After a restart the receiver does not work until it can be built.'
fi

%files
%license LICENSE
%doc README.md NOTICE.md
%{_bindir}/ruxone-c-fetch-firmware
%{_prefix}/lib/modprobe.d/ruxone-c.conf
%{tree}/

%changelog
* Tue Dec 29 2026 ruxone-c maintainers <ruxone.dev@gmail.com> - 0.2.0-1
- See CHANGELOG.md in the source archive.
