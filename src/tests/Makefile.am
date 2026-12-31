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

DISTCLEANFILES = atconfig atlocal $(TESTSUITE)

c_api = $(top_builddir)/src/api/c

AM_CPPFLAGS = -I$(top_srcdir)/include -I$(top_srcdir)/src/api/c $(GLIB_CFLAGS)
AM_CFLAGS = $(ERROR_CFLAGS)

# The `:;' works around a redirected compound command bash exit status bug.
package.m4: Makefile
	:;{ \
	  echo '# Signature of the current package.' && \
	  echo 'm4_define([AT_PACKAGE_NAME],      [$(PACKAGE_NAME)])' && \
	  echo 'm4_define([AT_PACKAGE_TARNAME],   [$(PACKAGE_TARNAME)])' && \
	  echo 'm4_define([AT_PACKAGE_VERSION],   [$(PACKAGE_VERSION)])' && \
	  echo 'm4_define([AT_PACKAGE_STRING],    [$(PACKAGE_STRING)])' && \
	  echo 'm4_define([AT_PACKAGE_BUGREPORT], [$(PACKAGE_BUGREPORT)])' && \
	  echo 'm4_define([AT_PACKAGE_URL],       [$(PACKAGE_URL)])'; \
	} > $@-t
	mv $@-t $@

atconfig: $(top_builddir)/config.status
	cd $(top_builddir) && ./config.status src/tests/$@

AUTOM4TE = autom4te
AUTOTEST = $(AUTOM4TE) --language=autotest

# Keep sorted in byte order, as "LC_ALL=C sort" does.
TESTSUITE_AT = \
	c_api.at \
	generic_module.at \
	python_client.at \
	python_module.at
TESTSUITE = ./testsuite
$(TESTSUITE): package.m4 testsuite.at $(TESTSUITE_AT)
	$(AUTOTEST) -I '$(srcdir)' -o $@.tmp $@.at
	mv $@.tmp $@

# Keep sorted in byte order, as "LC_ALL=C sort" does.
check_PROGRAMS = \
	addresses \
	clibrary \
	clibrary2 \
	clibrary3 \
	connection_recovery \
	long_message \
	module_quit \
	run_test \
	spd_cancel_long_message \
	spd_set_notifications_all

TESTS = module_quit

if pipewire_support
check_PROGRAMS += pipewire-rate
TESTS += pipewire-rate
pipewire_rate_SOURCES = pipewire-rate.c
pipewire_rate_CPPFLAGS = $(AM_CPPFLAGS) $(pipewire_CFLAGS)
pipewire_rate_LDADD = $(pipewire_LIBS)
endif

long_message_SOURCES = long_message.c
long_message_LDADD = $(c_api)/libspeechd.la $(EXTRA_SOCKET_LIBS)

module_quit_SOURCES = module_quit.c
module_quit_CPPFLAGS = $(AM_CPPFLAGS) -I$(top_srcdir)/src/modules \
	-I$(top_srcdir)/src/common
module_quit_LDADD = $(top_builddir)/src/modules/libspeechd_module.la

addresses_SOURCES = addresses.c
addresses_LDADD = $(c_api)/libspeechd.la $(GLIB_LIBS) $(EXTRA_SOCKET_LIBS)

clibrary_SOURCES = clibrary.c
clibrary_LDADD = $(c_api)/libspeechd.la $(EXTRA_SOCKET_LIBS)

clibrary2_SOURCES = clibrary2.c
clibrary2_LDADD = $(c_api)/libspeechd.la $(EXTRA_SOCKET_LIBS)

clibrary3_SOURCES = clibrary2.c
clibrary3_LDADD = $(c_api)/libspeechd.la $(EXTRA_SOCKET_LIBS) -lpthread
clibrary3_CPPFLAGS = $(AM_CPPFLAGS) -DTHOROUGH

connection_recovery_SOURCES = connection-recovery.c
connection_recovery_LDADD = $(c_api)/libspeechd.la $(EXTRA_SOCKET_LIBS)

spd_cancel_long_message_SOURCES = spd_cancel_long_message.c
spd_cancel_long_message_LDADD = $(c_api)/libspeechd.la $(EXTRA_SOCKET_LIBS)

spd_set_notifications_all_SOURCES = spd_set_notifications_all.c
spd_set_notifications_all_LDADD = $(c_api)/libspeechd.la $(EXTRA_SOCKET_LIBS)

run_test_SOURCES = run_test.c
run_test_LDADD = $(c_api)/libspeechd.la $(GLIB_LIBS) $(EXTRA_SOCKET_LIBS)

EXTRA_DIST= basic.test general.test keys.test priority_progress.test \
            pronunciation.test punctuation.test sound_icons.test spelling.test \
            ssml.test stop_and_pause.test voices.test yo.wav \
            atlocal.in testsuite.at $(TESTSUITE_AT) sayfortune.sh

clean-local:
	test ! -f $(TESTSUITE) || $(SHELL) $(TESTSUITE) --clean
	rm -f *.tmp
	rm -f -r autom4te.cache

# Run the test suite on the *installed* tree.
testinstall: atconfig $(TESTSUITE)
	$(SHELL) $(TESTSUITE) AUTOTEST_PATH="$(bindir)" TEST_PYTHONPATH="$(DESTDIR)$(pythondir)" $(TESTSUITEFLAGS)

CLEANFILES = package.m4

-include $(top_srcdir)/git.mk
