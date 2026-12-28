# SPDX-License-Identifier: GPL-2.0-or-later
# Puts the module's source where DKMS builds it, with the files around it.
# It neither builds nor loads the module: scripts/install.sh and the packages
# do that through DKMS. For a development build use "make -C module".
#   make install [DESTDIR=DIR] [VERSION=x.y.z]
#   make uninstall [DESTDIR=DIR] [VERSION=x.y.z]
VERSION ?= $(shell sed -n 's/^PACKAGE_VERSION="\(.*\)"$$/\1/p' packaging/dkms/dkms.conf)
PREFIX := /usr
source_dir = $(DESTDIR)$(PREFIX)/src/ruxone-c-$(VERSION)

all:
	@echo 'Use "make -C module" to build, or scripts/install.sh to install.'

install: check-version
	install -d "$(source_dir)/module"
	install -m 0644 module/Kbuild module/Makefile $(filter-out %_kunit.c,$(wildcard module/*.c)) module/*.h "$(source_dir)/module/"
	install -m 0755 packaging/dkms/kernel-check.sh "$(source_dir)/kernel-check.sh"
	sed 's/^PACKAGE_VERSION=.*/PACKAGE_VERSION="$(VERSION)"/' packaging/dkms/dkms.conf > "$(source_dir)/dkms.conf"
	chmod 0644 "$(source_dir)/dkms.conf"
	install -D -m 0644 packaging/ruxone-c.conf "$(DESTDIR)$(PREFIX)/lib/modprobe.d/ruxone-c.conf"
	install -D -m 0755 scripts/fetch-firmware.sh "$(DESTDIR)$(PREFIX)/bin/ruxone-c-fetch-firmware"

uninstall: check-version
	@test ! -e "$(source_dir)" || \
		{ grep -qxF 'PACKAGE_NAME="ruxone-c"' "$(source_dir)/dkms.conf" && \
		  grep -qxF 'PACKAGE_VERSION="$(VERSION)"' "$(source_dir)/dkms.conf"; } || \
		{ echo '$(source_dir) is not a ruxone-c installation' >&2; exit 1; }
	rm -rf -- "$(source_dir)"
	rm -f -- "$(DESTDIR)$(PREFIX)/lib/modprobe.d/ruxone-c.conf" "$(DESTDIR)$(PREFIX)/bin/ruxone-c-fetch-firmware"

check-version:
	@case '$(VERSION)' in ''|*[!A-Za-z0-9._+~]*) echo 'Bad VERSION: $(VERSION)' >&2; exit 1;; esac

.PHONY: all install uninstall check-version
