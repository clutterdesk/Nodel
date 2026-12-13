# Nodel
## Fast Dynamic Object with Optional Data Source
### Overview
The Nodel library consists of a dynamic object (the `Object` class), which can represent the data
types (as defined in nodel/support/types.h): 
- `nil`
- `bool`, `int64_t`, `uint64_t`, `double`
- `std::string`
- `std::vector<Object>`
- `std::map<Key, Object>`
- `tsl::ordered_map<Key, Object>`

A Nodel Object may be "bound" to a class derived from `nodel::DataSource`, which loads data on-demand
from an external storage location into memory.  

Nodel data sources are selected and configured by calling the `nodel::bind` function with a URI that
identifies the scheme of a data-source implementation, with the remaining elements of the URI
interpreted by the data-source implementation.  URI schemes are extensible.

The following code binds an Object to the current working directory:

```
auto wd = nodel::bind("file://?path=.");
```

The Nodel filesystem data-source (see include/nodel/filesystem/Directory.h) represents a directory
with a `tsl::ordered_map<Key, Object>`, where the keys are the file names, and the values are Objects 
bound to a `nodel::filesystem::File` data-source. A data-source load operation is triggered when a
bound object is accessed using one of the `nodel::Object` methods.

Nodel Objects are reference counted. A `nodel::Object` instance is a reference to its underying data.

If you link with cpptrace, Nodel exceptions will contain backtraces.

Nodel provides its own homegrown JSON and CSV parsers, both of which are stream-based and reduce
external dependencies.

Nodel includes two example DataSource implementations - one for the filesystem, and one for RocksDB.
The filesystem DataSource collection is extensible and a the RocksDB DataSource additionally provides
integration with the filesystem DataSource.  In this way, you can navigate through data stored in
json files, csv files, text files, binary files, as well as RocksDB databases, with a unified
data model.

Nodel interns string keys in a thread-local hash map by default.  A thread may instead intern
string keys in a single, synchronized, global hash map by calling `nodel::use_global_interns()`
(or `nodel.use_global_interns()` / `with nodel.global_interns():` in Python), so that models
built on one thread can be passed to other threads.  Nodel objects are not thread-safe, so the
application must serialize access to models shared between threads.

Nodel provides key and value iterators that transparently use DataSource-specific iterators.  For
example, if you are iterating the keys of an Object backed by a [RocksDB](https://rocksdb.org/) database,
the iteration is actually performed by the native RocksDB Iterator.

Nodel includes a Python 3.x C-API extension, which supports URI binding to take advantage of whatever
URI schemes have been registered in the Nodel build.

"Nodel" is a portmanteau of "node" and "model", where "node" refers to a node in a tree.


## How To Build
[This section is out of date.  Build with cmake.]
The CMakeLists.txt has limited testing, so if you have trouble building with it, the core features can be 
built without external dependencies using the following compiler flags:

```
--std=c++20 -I<NODEL_DIRECTORY>/include -Wall -O2
```

If you compile and link with the excellent [cpptrace](https://github.com/jeremy-rifkin/cpptrace) library, 
all Nodel exceptions will have backtraces.

To build with [RocksDB](https://rocksdb.org/) support, just add the compiler and linker flags required by RocksDB.

To build and install the Python C-API, run the following commands:

```
cd <NODEL_DIRECTORY>/pyext
python3 -m build
pip install dist/nodel*.whl
```

### Cross-compiling for Windows
The unit tests can be cross-compiled for Windows x64 (MSVC ABI) from macOS or Linux using clang-cl, lld-link,
and an MSVC CRT / Windows SDK fetched with [xwin](https://github.com/Jake-Shadle/xwin).  The Python extension,
RocksDB support and documentation are skipped when cross-compiling.

```
brew install llvm ninja
cargo install xwin --locked     # Rust < 1.85: cargo install xwin --version 0.6.5 --locked
xwin --accept-license --arch x86_64 --cache-dir ~/.xwin-cache splat --include-debug-libs --output ~/.xwin

cmake --preset windows-x64
cmake --build --preset windows-x64
```

The output is `build-win64/nodel_test.exe`, which needs the Visual C++ Redistributable to run.  `lld-link` is
taken from Homebrew's `lld` if installed, otherwise from the rustup toolchain.  Keep xwin's `--cache-dir` on the
same volume as `--output`; by default it caches in the current directory.  Tool locations can be overridden
with `-DLLVM_ROOT=...`, `-DLLD_ROOT=...` and `-DXWIN_DIR=...`.

## Quick Start

```
#include <nodel/core.h>
#include <nodel/filesystem.h>
#include <iostream>

NODEL_CORE_INIT;       // initialize thread-local string intern maps
NODEL_FILESYSTEM_INIT; // initialize thread-local extension registry (the default registry)

using namespace nodel;

int main(int argc, char** argv) {
    filesystem::configure();                // Register the "file:" URI scheme
    Object dir = bind("file://?path=.");    // Bind an object to a relative path
    for (const auto& f: dir.iter_keys())    // Iterate the names of the files
        std::cout << f << std::endl;
}
```

## Python Quick Start
```
import nodel as nd
wd = nd.bind("file://?path=.")
print(list(wd))
```

## Network Filesystems (SFTP and SMB)
The `sftp` and `smb` URI schemes bind a directory on a server, which then behaves like a `file://` directory:
directories are maps, files with a registered extension (`.json`, `.csv`, `.txt`, `.zip`, `.tar`, `.tgz`) load
when they are first accessed, and `save()` writes changed files, creates new ones, and deletes removed ones.  As
with `file://`, the directory is read-only unless the `perm` query parameter says otherwise.

```
#include <nodel/sftp.hxx>
#include <nodel/smb.hxx>

nodel::sftp::configure();   // register the "sftp" scheme
nodel::smb::configure();    // register the "smb" scheme

auto home = nodel::bind("sftp://me@host?path=projects&perm=rw");      // relative to the login directory
auto logs = nodel::bind("sftp://host:2222/var/log/app");              // absolute path, read-only
auto docs = nodel::bind("smb://WORK;me@fileserver/share/docs?perm=rw"); // the first path element is the share
```

| Scheme | URI | Query parameters |
|--------|-----|------------------|
| `sftp` | `sftp://[user@]host[:port]/abs/path` or `sftp://[user@]host[:port]?path=rel/path` | `perm`, `throw`, `timeout` (seconds) |
| `smb`  | `smb://[DOMAIN;user@]host[:port]/share[/path]` or `smb://[DOMAIN;user@]host[:port]?path=share/path` | `perm`, `throw`, `timeout` (seconds), `seal=1` (require encryption) |

Authentication:
- **SFTP** uses [libssh](https://www.libssh.org), so `~/.ssh/config` applies (host aliases, `User`,
  `IdentityFile`).  The server's host key must already be in `known_hosts`: connect to it once with `ssh`.
  Keys come from `ssh-agent` and the key files.  If those fail, a password comes from
  `sftp::Options::credentials`, if one is set.
- **SMB** uses [libsmb2](https://github.com/sahlberg/libsmb2) (SMB2/3, message signing enabled).  The password
  comes from `smb::Options::credentials`.  Without one, it comes from the file named by the `NTLM_USER_FILE`
  environment variable, whose lines have the form `DOMAIN:USER:PASSWORD`.
- Passwords are never accepted in URIs.

The connection opens when the bound Object is first used, and is opened again if it's lost.  Files are read
through seekable remote streams, so opening a `.zip` transfers only its directory and the entries you access.
A gzip-compressed tar archive is transferred whole.  An open `.zip` or uncompressed `.tar` keeps its remote file
open until its Object is freed.  SMB servers refuse to replace or delete a file that is open, so before saving or
deleting a file, nodel closes it in the other Objects that the same thread bound with `smb://`.  It's opened again
when one of them next reads it, and that read fails ("File changed since it was opened", or "File was deleted
since it was opened") if the file was replaced or deleted.  The entries those Objects already read are unaffected.
Saving still fails ("File is in use") while another thread, process or client has the file open.

Both libraries are optional: CMake finds them with `pkg-config` and enables each scheme, its tests, and its
support in the Python extension, only if its library is found.  Both are LGPL-2.1, so they are always linked
dynamically.  libssh is available from Homebrew (`brew install libssh`).  libsmb2 is not in Homebrew, so if
`pkg-config` doesn't find it, CMake fetches libsmb2 v6.0.0 and builds it as a shared library in the build directory
(set `-DNODEL_FETCH_LIBSMB2=OFF` to prevent this).  On macOS, that copy is built without Kerberos, so logins use NTLM.
The Python extension finds that copy through an rpath into the build directory, so the wheel only works on the
machine that built it.  The tests that need a server are skipped unless `NODEL_TEST_SFTP_URI` or
`NODEL_TEST_SMB_URI` is set (see `test/test_sftp.cxx`, `test/test_smb.cxx` and `pyext/test/test_net.py`).

## Python Attribute Syntax
In the Python extension, the keys of map objects can be accessed as if they were *attributes*, for convenience.
In other words, `map.foo` is the equivalent to `map['foo']`, for any key that is also a valid Python identifier -
see [Python Attribute Syntax](https://docs.python.org/3/reference/expressions.html#attribute-references).  For
this reason, the methods of the C++ Nodel Object are implemented as free functions in the `nodel` namespace in
Python - for example, `nodel.iter_values` as opposed to `Object::iter_values`.  Use `dir(nodel)` to see the available 
functions and `help(nodel.<function>)` for documentation.

## API Documentation and Examples
[Nodel API documentation](https://clutterdesk.github.io/Nodel)

### Similar Projects
See Niels Lohmann project, [json](https://github.com/nlohmann/json).
