from setuptools import Extension, setup
from setuptools.command.build_ext import build_ext
from concurrent.futures import ThreadPoolExecutor
import os
import re
import glob
import sys


class parallel_build_ext(build_ext):
    """Compile the sources of each extension concurrently.

    setuptools compiles the sources of a single extension serially (its --parallel option
    only parallelizes across extensions), so replace the compiler's compile method with one
    that dispatches each object to a thread pool. NODEL_PYEXT_JOBS sets the job count.
    """

    def build_extensions(self):
        compiler = self.compiler
        jobs = int(os.environ.get('NODEL_PYEXT_JOBS', 0)) or os.cpu_count() or 1

        def compile(sources, output_dir=None, macros=None, include_dirs=None, debug=0,
                    extra_preargs=None, extra_postargs=None, depends=None):
            macros, objects, extra_postargs, pp_opts, build = compiler._setup_compile(
                output_dir, macros, include_dirs, sources, depends, extra_postargs)
            cc_args = compiler._get_cc_args(pp_opts, debug, extra_preargs)

            def compile_one(obj):
                src, ext = build[obj]
                compiler._compile(obj, src, ext, cc_args, extra_postargs, pp_opts)

            with ThreadPoolExecutor(jobs) as pool:
                list(pool.map(compile_one, objects))
            return objects

        compiler.compile = compile
        super().build_extensions()


nodel_rocksdb = int(os.environ.get('NODEL_PYEXT_ROCKSDB_FOUND', False))

# network filesystems: "sftp" (libssh) and "smb" (libsmb2), linked dynamically
nodel_sftp = int(os.environ.get('NODEL_PYEXT_SFTP_FOUND') or 0)
nodel_smb = int(os.environ.get('NODEL_PYEXT_SMB_FOUND') or 0)

# curses table viewer (nodel.view): on by default except on Windows
nodel_tview = int(os.environ.get('NODEL_PYEXT_TVIEW', sys.platform != 'win32'))
nodel_curses = os.environ.get('NODEL_PYEXT_CURSES', 'ncurses' if sys.platform == 'darwin' else 'ncursesw')
nodel_pyext_include = re.split(r'\s+', os.environ.get('NODEL_PYEXT_INCLUDE'))
nodel_pyext_lib_path = re.split(r'\s+', os.environ.get('NODEL_PYEXT_LIB_PATH'))

# directories of shared libraries that are not installed, such as a libsmb2 built by CMake
nodel_pyext_rpath = [path for path in re.split(r'\s+', os.environ.get('NODEL_PYEXT_RPATH', '')) if path]

cond_libs = [
    ('dwarf', 1),
    ('zstd', 1),
    ('cpptrace', 1),
    ('fmt', 1),
    (os.environ.get('NODEL_PYEXT_ZLIB', 'z'), 1),
    ('rocksdb', nodel_rocksdb),
    ('ssh', nodel_sftp),
    ('smb2', nodel_smb),
    (nodel_curses, nodel_tview)
]

setup(
    cmdclass={'build_ext': parallel_build_ext},
    packages=['nodel'],
    package_dir={'': 'src'},
    ext_modules=[
        Extension(
            name='nodel._nodel',
            version='0.2',
            url='https://github.com/clutterdesk/Nodel',
            define_macros=[
                ('PYNODEL_ROCKSDB', nodel_rocksdb),
                ('PYNODEL_TVIEW', nodel_tview),
                ('PYNODEL_SFTP', nodel_sftp),
                ('PYNODEL_SMB', nodel_smb)
            ],
            sources=[
                'module.cxx', 
                'NodelObject.cxx', 
                'NodelKeyIter.cxx',
                'NodelValueIter.cxx',
                'NodelItemIter.cxx',
                'NodelTreeIter.cxx',
                'NodelQuery.cxx'
            ] + (['tview.cxx'] if nodel_tview else []),
            include_dirs=nodel_pyext_include,
            extra_compile_args=[
                '--std=c++20'
            ],
            library_dirs=nodel_pyext_lib_path,
            libraries=[lib for (lib, cond) in cond_libs if cond],
            extra_link_args=[f'-Wl,-rpath,{path}' for path in nodel_pyext_rpath]
        ),
    ]
)