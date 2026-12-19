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

if HAVE_PYTHON
html-local: $(srcdir)/speechd.client.html
endif

ALL_TARGETS =
if BUILD_HTML_DOC
ALL_TARGETS += html
endif

all-local: $(ALL_TARGETS)

MAKEINFOHTML = $(MAKEINFO) --html --no-split

info_TEXINFOS = ssip.texi speech-dispatcher.texi spd-say.texi speech-dispatcher-cs.texi
EXTRA_DIST = figures pydoc.css pydoc-html.py

speech_dispatcher_TEXINFOS = gpl.texi fdl.texi speech-dispatcher.texi
speech_dispatcher_cs_TEXINFOS = gpl.texi fdl.texi speech-dispatcher-cs.texi
ssip_TEXINFOS = gpl.texi fdl.texi

# Writes the HTML documentation of the module given as argument in
# $(srcdir), where it is committed
PYDOC = $(PYTHON) $(srcdir)/pydoc-html.py $(top_builddir) $(srcdir)

$(srcdir)/speechd.client.html: $(top_srcdir)/src/api/python/speechd/client.py $(srcdir)/pydoc-html.py
	PYTHONPATH=$(top_builddir)/src/api/python $(PYDOC) speechd.client
	sed -i -e 's_</title>_</title><style>$(shell cat $(srcdir)/pydoc.css)</style>_' $@

CLEANFILES = spd-say.info \
	speech-dispatcher-cs.info \
	speech-dispatcher.info \
	ssip.info \
	stamp-1 \
	stamp-vti \
	version-2.texi \
	version.texi

DISTCLEANFILES = \
	spd-say.html \
	spd-say.dvi \
	speech-dispatcher-cs.html \
	speech-dispatcher-cs.dvi \
	speech-dispatcher.html \
	speech-dispatcher.dvi \
	speechd.client.html \
	ssip.html \
	ssip.dvi \
	mdate-sh \
	texinfo.tex

# Keep .html versions in the public web repository
clean-aminfo:

-include $(top_srcdir)/git.mk
