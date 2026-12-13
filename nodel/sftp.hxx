/// @b License: @n Apache License v2.0
/// @copyright Robert Dunnagan
#pragma once

#include <nodel/sftp/SftpFileSystem.hxx>
#include <nodel/net/common.hxx>
#include <nodel/filesystem.hxx>
#include <nodel/core/uri.hxx>

namespace nodel::sftp {

/////////////////////////////////////////////////////////////////////////////
/// Enable the "sftp" URI scheme, which binds a directory on an SFTP server.
/// - Requires libssh (https://www.libssh.org), linked dynamically: it is
///   licensed under the LGPL.
/// - URI forms:
///   - `sftp://[user@]host[:port]/absolute/path?perm=rw`
///   - `sftp://[user@]host[:port]?path=relative/path`, relative to the login
///     directory.
/// - The host may be an alias in ~/.ssh/config, whose settings apply.
/// - Query parameters: "perm" and "throw" (see DataSource::Options), and
///   "timeout", the connection timeout in seconds.
/// - Like the "file" scheme, the bound directory is read-only unless the
///   "perm" query parameter says otherwise.
/// - Files are associated with DataSources by nodel::net::default_registry().
/// - See SftpFileSystem for how the server and user are authenticated.
/////////////////////////////////////////////////////////////////////////////
inline
void configure(Options options = {}) {
    register_uri_scheme("sftp", [options] (const URI& uri, DataSource::Origin origin) -> DataSource* {
        auto p_ds = new filesystem::Directory(new filesystem::Registry{net::default_registry()},
                                              new SftpFileSystem(uri, options), origin);
        p_ds->set_options(options.base);
        return p_ds;
    });
}

} // namespace nodel::sftp
