/// @b License: @n Apache License v2.0
/// @copyright Robert Dunnagan
#pragma once

#include <nodel/smb/SmbFileSystem.hxx>
#include <nodel/net/common.hxx>
#include <nodel/filesystem.hxx>
#include <nodel/core/uri.hxx>

namespace nodel::smb {

/////////////////////////////////////////////////////////////////////////////
/// Enable the "smb" URI scheme, which binds a directory on an SMB2/3 share.
/// - Requires libsmb2 (https://github.com/sahlberg/libsmb2), linked
///   dynamically: it is licensed under the LGPL.
/// - URI forms:
///   - `smb://[DOMAIN;user@]host[:port]/share[/path]?perm=rw`
///   - `smb://[DOMAIN;user@]host[:port]?path=share/path`
/// - The first element of the path is the share.
/// - Query parameters: "perm" and "throw" (see DataSource::Options),
///   "timeout", the request timeout in seconds, and "seal=1", to require
///   encryption.
/// - Like the "file" scheme, the bound directory is read-only unless the
///   "perm" query parameter says otherwise.
/// - Files are associated with DataSources by nodel::net::default_registry().
/// - See SmbFileSystem for how the user is authenticated.
/////////////////////////////////////////////////////////////////////////////
inline
void configure(Options options = {}) {
    register_uri_scheme("smb", [options] (const URI& uri, DataSource::Origin origin) -> DataSource* {
        auto p_ds = new filesystem::Directory(new filesystem::Registry{net::default_registry()},
                                              new SmbFileSystem(uri, options), origin);
        p_ds->set_options(options.base);
        return p_ds;
    });
}

} // namespace nodel::smb
