"""Nodel Python Extension

The extension is implemented in the nodel._nodel C module, whose public names are
re-exported here. Optional pure-Python submodules, such as nodel.ipython, live
alongside it in this package.
"""

from nodel._nodel import *
from nodel._nodel import __doc__
