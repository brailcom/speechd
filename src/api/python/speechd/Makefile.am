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

speechd_pythondir = $(pyexecdir)/speechd
speechd_python_PYTHON = __init__.py _test.py client.py

nodist_speechd_python_PYTHON = paths.py

edit = sed  \
	-e 's:@spd_socket_path[@]:$(spd_socket_path):g' \
	-e 's|@SPD_DEFAULT_SERVER_ADDRESSES[@]|$(SPD_DEFAULT_SERVER_ADDRESSES)|g' \
	-e 's:@MAX_UNIX_SOCKET_PATH_LENGTH[@]:$(MAX_UNIX_SOCKET_PATH_LENGTH):g' \
	-e 's:@bindir[@]:$(bindir):g'

all: paths.py

paths.py: Makefile
	rm -f $@
	srcdir=; \
	test -f ./$@.in || srcdir=$(srcdir)/; \
	$(edit) $${srcdir}$@.in > $@
	test -f client.py || ln -s $(srcdir)/client.py .
	test -f __init__.py || ln -s $(srcdir)/__init__.py .

paths.py: $(srcdir)/paths.py.in

CLEANFILES = paths.py

EXTRA_DIST = paths.py.in

clean-local:
	rm -fr __pycache__

-include $(top_srcdir)/git.mk
