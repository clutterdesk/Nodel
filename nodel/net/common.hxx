/// @b License: @n Apache License v2.0
/// @copyright Robert Dunnagan
#pragma once

#include <nodel/filesystem.hxx>
#include <nodel/core/Object.hxx>

#include <functional>
#include <optional>
#include <string>

/////////////////////////////////////////////////////////////////////////////
/// Support shared by the network filesystem URI schemes ("sftp" and "smb").
/////////////////////////////////////////////////////////////////////////////
namespace nodel::net {

/// Credentials for a network filesystem.
struct Credentials
{
    std::string user;      ///< If not empty, replaces the user in the URI (SMB only).
    std::string password;
    std::string domain;    ///< If not empty, replaces the domain in the URI (SMB only).
};

/////////////////////////////////////////////////////////////////////////////
/// Returns the credentials to use for a URI, or std::nullopt.
/// - The argument holds the parts of the URI (see nodel::URI).
/// - Passwords are never taken from the URI itself.
/////////////////////////////////////////////////////////////////////////////
using CredentialProvider = std::function<std::optional<Credentials>(const Object& uri)>;

/////////////////////////////////////////////////////////////////////////////
/// Returns the *thread-local* registry used by the network URI schemes.
/// - It starts with the default associations of the "file" scheme (json,
///   csv, txt, zip, tar), but without those that open local files directly,
///   such as hash table and RocksDB databases.
/// - Changes affect Objects bound afterwards in the current thread.
/////////////////////////////////////////////////////////////////////////////
inline
filesystem::Registry& default_registry() {
    static thread_local filesystem::Registry registry;
    if (registry.is_empty()) filesystem::impl::init_default_registry(registry);
    return registry;
}

namespace impl {

/// Returns the user in @p uri, rejecting a password.
inline
std::string uri_user(const Object& uri, const char* scheme) {
    auto user = uri.get("user"_key);
    if (user == nil) return {};
    auto user_s = user.to_str();
    if (user_s.find(':') != std::string::npos) {
        throw NodelException(std::string{scheme} + " URIs may not contain a password; "
                             "use a credential provider instead");
    }
    return user_s;
}

/// Returns the host in @p uri.
/// @throw NodelException if there is no host.
inline
std::string uri_host(const Object& uri, const char* scheme) {
    auto host = uri.get("host"_key);
    if (host == nil || host.to_str().empty())
        throw NodelException(std::string{scheme} + " URI has no host");
    return host.to_str();
}

/// Returns the port in @p uri, or 0.
inline
unsigned uri_port(const Object& uri) {
    auto port = uri.get("port"_key);
    return (port == nil)? 0: (unsigned)port.as<Int>();
}

/// Returns the "timeout" query parameter, in seconds, or @p default_timeout.
inline
long uri_timeout(const Object& uri, long default_timeout) {
    auto timeout = uri.get("query.timeout"_path);
    if (timeout == nil) return default_timeout;
    try {
        return std::stol(timeout.to_str());
    } catch (const std::exception&) {
        throw NodelException("invalid timeout in URI: " + timeout.to_str());
    }
}

/// Returns true if the query parameter @p name is "1", "true" or "yes".
inline
bool uri_flag(const Object& uri, const Key& name) {
    auto query = uri.get("query"_key);
    if (!nodel::is_map(query)) return false;
    auto value = query.get(name);
    if (value == nil) return false;
    auto value_s = value.to_str();
    return value_s == "1" || value_s == "true" || value_s == "yes";
}

/// Returns "[user@]host[:port]".
inline
std::string authority(const std::string& user, const std::string& host, unsigned port) {
    std::string result;
    if (!user.empty()) result += user + '@';
    result += host;
    if (port > 0) result += ':' + std::to_string(port);
    return result;
}

} // namespace impl
} // namespace nodel::net
