# pydoc-html.py - write the HTML documentation of a Python module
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

"""Write the HTML documentation of a module, as "pydoc3 -w" does.

Usage: pydoc-html.py TOP_DIR OUT_DIR MODULE

The page is written in OUT_DIR. It links to the module's source file
by its path relative to TOP_DIR, seen from the doc directory, where
pydoc writes its absolute path. The absolute path depends on the
machine that generated the page, so that the committed page would
change with each developer who regenerates it. pydoc has no option for
this: the link is made by HTMLDoc.filelink, which is redefined here.
"""

import os
import sys
import pydoc


class RelativeHTMLDoc(pydoc.HTMLDoc):

    def __init__(self, top_dir):
        super().__init__()
        # Absolute, since the current directory changes
        self._top_dir = os.path.abspath(top_dir)

    def filelink(self, url, path):
        path = os.path.relpath(path, self._top_dir)
        return '<a href="../%s">%s</a>' % (path, path)


top_dir, out_dir, module = sys.argv[1:]
pydoc.html = RelativeHTMLDoc(top_dir)
# Import the module before changing directory: its search path may be
# relative
module, name = pydoc.resolve(module)
os.chdir(out_dir)
pydoc.writedoc(module)
