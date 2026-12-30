#
# Copyright (C) 2002 - 2018 Brailcom, o.p.s.
#
# This is free software; you can redistribute it and/or modify it
# under the terms of the GNU General Public License as published by
# the Free Software Foundation; either version 2, or (at your option)
# any later version.
#
# This software is distributed in the hope that it will be useful,
# but WITHOUT ANY WARRANTY; without even the implied warranty of
# MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
# General Public License for more details.
#
# You should have received a copy of the GNU General Public License
# along with this program.  If not, see <https://www.gnu.org/licenses/>.
#

## Process this file with automake to produce Makefile.in

pkgconfigdir = $(libdir)/pkgconfig
pkgconfig_DATA = speech-dispatcher.pc

BUILT_SOURCES = $(top_srcdir)/.version

SUBDIRS = include src
if !LIBS_ONLY
SUBDIRS += locale config po
endif

if ENABLE_DOC
SUBDIRS += doc
endif

# Keep sorted in byte order, as "LC_ALL=C sort" does.
EXTRA_DIST = \
	ANNOUNCE \
	BUGS \
	COPYING.GPL-2 \
	COPYING.GPL-3 \
	COPYING.LGPL \
	FAQ \
	README.md \
	README.overview.md \
	README.packagers \
	README.style.md \
	README.translators \
	build-aux/check-server-addresses \
	build.sh \
	config.rpath \
	po/Makevars.in \
	po/README \
	speech-dispatcher.service.in \
	speech-dispatcherd.service.in \
	sysusers.d/speech-dispatcher.conf \
	logrotate.d/speech-dispatcher

CLEANFILES=
DISTCLEANFILES=

MAINTAINERCLEANFILES=configure

AM_DISTCHECK_CONFIGURE_FLAGS=--without-systemdsystemunitdir --without-systemduserunitdir

if INSTALL_SYSTEM_UNITS
nodist_systemdsystemunit_DATA = \
	speech-dispatcherd.service speech-dispatcherd.socket
endif
if INSTALL_SYSUSERS
sysusers_DATA = \
	sysusers.d/speech-dispatcher.conf
# Along with the sysusers.d file: the logrotate file rotates the logs
# as the speech-dispatcher user, and logrotate reports an error on
# each run if that user does not exist
logrotatedir = $(sysconfdir)/logrotate.d
logrotate_DATA = \
	logrotate.d/speech-dispatcher
endif
if INSTALL_USER_UNITS
nodist_systemduserunit_DATA = \
	speech-dispatcher.service speech-dispatcher.socket
endif
CLEANFILES += \
	speech-dispatcherd.service speech-dispatcher.service
DISTCLEANFILES += \
	po/Makevars
%.service: %.service.in
	$(AM_V_GEN)sed -e 's,@bindir\@,$(bindir),g' $< > $@

testinstall: install check
	cd src/tests && $(MAKE) $(AM_MAKEFLAGS) testinstall

$(top_srcdir)/.version:
	echo $(VERSION) > $@-t && mv $@-t $@

dist-hook:
	echo $(VERSION) > $(distdir)/.tarball-version
	echo $(VERSION) > $(distdir)/.version

-include $(top_srcdir)/git.mk

GITIGNOREFILES = $(GITIGNORE_MAINTAINERCLEANFILES_TOPLEVEL) py-compile

ACLOCAL_AMFLAGS = -I m4
