/// @b License: @n Apache License v2.0
/// @copyright Robert Dunnagan
#pragma once

#include <nodel/net/common.hxx>
#include <nodel/filesystem/FileSystem.hxx>
#include <nodel/filesystem/RemoteStream.hxx>

#include <libssh/libssh.h>
#include <libssh/sftp.h>

#include <fcntl.h>
#include <memory>
#include <string>
#include <vector>

namespace nodel::sftp {

/// Options of the "sftp" URI scheme (see nodel::sftp::configure).
struct Options
{
    /// Options of the DataSource bound to the URI.  The "perm" and "throw"
    /// query parameters of the URI override them.
    DataSource::Options base;

    /// Provides a password, if public key authentication fails.
    net::CredentialProvider credentials;

    /// The known_hosts file, if not the one named in ~/.ssh/config, or ~/.ssh/known_hosts.
    std::string known_hosts;

    /// A private key file to try, in addition to ssh-agent and the default key files.
    std::string identity;

    /// The connection timeout, in seconds, or 0 for the libssh default.
    /// The "timeout" query parameter of the URI overrides it.
    long timeout = 0;
};

namespace impl {

using filesystem::FileSystemError;
using filesystem::RemoteFile;

/// An SSH connection, and its SFTP session.
struct Session
{
    Session() = default;
    Session(const Session&) = delete;
    Session& operator = (const Session&) = delete;

    ~Session() {
        if (sftp != nullptr) sftp_free(sftp);
        if (ssh != nullptr) {
            ssh_disconnect(ssh);
            ssh_free(ssh);
        }
    }

    ssh_session ssh = nullptr;
    sftp_session sftp = nullptr;
};

/// Returns a description of an SFTP status code.
inline
const char* status_message(int status) {
    switch (status) {
        case SSH_FX_OK:                  return "Success";
        case SSH_FX_EOF:                 return "End of file";
        case SSH_FX_NO_SUCH_FILE:        return "No such file or directory";
        case SSH_FX_PERMISSION_DENIED:   return "Permission denied";
        case SSH_FX_FAILURE:             return "Failure";
        case SSH_FX_BAD_MESSAGE:         return "Bad message";
        case SSH_FX_NO_CONNECTION:       return "No connection";
        case SSH_FX_CONNECTION_LOST:     return "Connection lost";
        case SSH_FX_OP_UNSUPPORTED:      return "Operation not supported";
        case SSH_FX_INVALID_HANDLE:      return "Invalid handle";
        case SSH_FX_NO_SUCH_PATH:        return "No such path";
        case SSH_FX_FILE_ALREADY_EXISTS: return "File exists";
        case SSH_FX_WRITE_PROTECT:       return "Write protected";
        case SSH_FX_NO_MEDIA:            return "No media";
        default:                         return "Unknown error";
    }
}

/// Returns the error of the last operation of @p session.
inline
FileSystemError session_error(const Session& session) {
    int status = (session.sftp != nullptr)? sftp_get_error(session.sftp): SSH_FX_OK;
    bool connected = session.ssh != nullptr && ssh_is_connected(session.ssh);
    if (status != SSH_FX_OK && connected)
        return FileSystemError(status_message(status));
    std::string error = (session.ssh != nullptr)? ssh_get_error(session.ssh): "";
    if (error.empty()) error = status_message(status);
    return FileSystemError(std::move(error));
}

/// An open SFTP file.
class SftpFile : public RemoteFile
{
  public:
    SftpFile(const std::shared_ptr<Session>& p_session, sftp_file file) : mp_session{p_session}, m_file{file} {}

    ~SftpFile() override { if (m_file != nullptr) sftp_close(m_file); }

    size_t pread(uint64_t offset, char* buf, size_t size) override {
        if (sftp_seek64(m_file, offset) < 0) throw session_error(*mp_session);
        auto count = sftp_read(m_file, buf, size);
        if (count < 0) throw session_error(*mp_session);
        return size_t(count);
    }

    size_t pwrite(uint64_t offset, const char* buf, size_t size) override {
        if (sftp_seek64(m_file, offset) < 0) throw session_error(*mp_session);
        auto count = sftp_write(m_file, buf, size);
        if (count <= 0) throw session_error(*mp_session);
        return size_t(count);
    }

    void close() override {
        auto file = m_file;
        m_file = nullptr;
        if (file != nullptr && sftp_close(file) < 0) throw session_error(*mp_session);
    }

  private:
    std::shared_ptr<Session> mp_session;
    sftp_file m_file;
};

/// Frees sftp_attributes when it goes out of scope.
struct Attributes
{
    Attributes(sftp_attributes p) : p{p} {}
    ~Attributes() { if (p != nullptr) sftp_attributes_free(p); }
    Attributes(const Attributes&) = delete;
    Attributes& operator = (const Attributes&) = delete;
    sftp_attributes operator -> () const { return p; }
    explicit operator bool () const { return p != nullptr; }
    sftp_attributes p;
};

} // namespace impl


/////////////////////////////////////////////////////////////////////////////
/// A FileSystem reached through SFTP, using libssh.
/// - It connects when it is first used, and again after the connection is
///   lost.
/// - The server's host key must be in known_hosts.  Authentication uses
///   ssh-agent, then the key files in ~/.ssh/config and the default key
///   files, then a password from Options::credentials, if any.
/// - Relative paths are relative to the login directory.
/////////////////////////////////////////////////////////////////////////////
class SftpFileSystem : public filesystem::FileSystem
{
  public:
    using DirEntry = filesystem::DirEntry;
    using FileStatus = filesystem::FileStatus;
    using FileSystemError = filesystem::FileSystemError;
    using InputFile = filesystem::InputFile;
    using OutputFile = filesystem::OutputFile;

    /// @param uri The parts of the URI: "user", "host" and "port", and the
    ///   "timeout" query parameter, are used.
    /// @throw NodelException if the URI has no host, or has a password.
    SftpFileSystem(const Object& uri, const Options& options = {})
      : m_options{options}
      , m_uri{uri}
      , m_user{net::impl::uri_user(uri, "sftp")}
      , m_host{net::impl::uri_host(uri, "sftp")}
      , m_port{net::impl::uri_port(uri)}
      , m_timeout{net::impl::uri_timeout(uri, options.timeout)}
    {}

    void configure(const Object&, path& root) override {
        if (root.empty()) root = ".";
    }

    std::vector<DirEntry> list_directory(const path& dir) override;
    FileStatus status(const path& p) override;
    std::unique_ptr<InputFile> open_read(const path& p) override;
    std::unique_ptr<OutputFile> open_write(const path& p, bool binary) override;
    void create_directory(const path& p) override;
    void remove(const path& p) override;
    void remove_all(const path& p) override;
    void rename(const path& from, const path& to) override;

    std::string describe(const path& p) const override {
        auto fpath = p.generic_string();
        if (!p.is_absolute()) fpath = "/~/" + fpath;
        return "sftp://" + net::impl::authority(m_user, m_host, m_port) + fpath;
    }

  private:
    impl::Session& session();
    std::shared_ptr<impl::Session> connect();
    void verify_host(ssh_session ssh);
    void authenticate(ssh_session ssh);
    [[noreturn]] void fail();
    int last_status() const;
    void remove_tree(const std::string& fpath);

    Options m_options;
    Object m_uri;
    std::string m_user;
    std::string m_host;
    unsigned m_port;
    long m_timeout;
    std::shared_ptr<impl::Session> mp_session;
};


inline
impl::Session& SftpFileSystem::session() {
    if (!mp_session || !ssh_is_connected(mp_session->ssh))
        mp_session = connect();
    return *mp_session;
}

inline
std::shared_ptr<impl::Session> SftpFileSystem::connect() {
    mp_session.reset();
    auto where = net::impl::authority(m_user, m_host, m_port);
    auto p_session = std::make_shared<impl::Session>();
    auto ssh = p_session->ssh = ssh_new();
    if (ssh == nullptr) throw FileSystemError("unable to create SSH session");

    ssh_options_set(ssh, SSH_OPTIONS_HOST, m_host.c_str());
    if (m_port > 0) ssh_options_set(ssh, SSH_OPTIONS_PORT, &m_port);
    if (!m_user.empty()) ssh_options_set(ssh, SSH_OPTIONS_USER, m_user.c_str());
    if (m_timeout > 0) ssh_options_set(ssh, SSH_OPTIONS_TIMEOUT, &m_timeout);
    if (!m_options.known_hosts.empty()) ssh_options_set(ssh, SSH_OPTIONS_KNOWNHOSTS, m_options.known_hosts.c_str());
    if (!m_options.identity.empty()) ssh_options_set(ssh, SSH_OPTIONS_ADD_IDENTITY, m_options.identity.c_str());

    // options already set take precedence over ~/.ssh/config
    if (ssh_options_parse_config(ssh, nullptr) < 0)
        throw FileSystemError(std::string{"unable to read ssh config: "} + ssh_get_error(ssh));

    if (ssh_connect(ssh) != SSH_OK)
        throw FileSystemError("unable to connect to " + where + ": " + ssh_get_error(ssh));

    verify_host(ssh);
    authenticate(ssh);

    auto sftp = p_session->sftp = sftp_new(ssh);
    if (sftp == nullptr)
        throw FileSystemError("unable to start SFTP on " + where + ": " + ssh_get_error(ssh));
    if (sftp_init(sftp) != SSH_OK)
        throw FileSystemError("unable to start SFTP on " + where + ": " + ssh_get_error(ssh));

    return p_session;
}

inline
void SftpFileSystem::verify_host(ssh_session ssh) {
    std::string host = m_host;
    if (m_port > 0 && m_port != 22) host = '[' + host + "]:" + std::to_string(m_port);
    switch (ssh_session_is_known_server(ssh)) {
        case SSH_KNOWN_HOSTS_OK:
            return;
        case SSH_KNOWN_HOSTS_CHANGED:
            throw FileSystemError("the host key of " + host + " does not match known_hosts: "
                                  "it may have been replaced, or the connection intercepted");
        case SSH_KNOWN_HOSTS_OTHER:
            throw FileSystemError("the host key of " + host + " is of a different type than the one in known_hosts");
        case SSH_KNOWN_HOSTS_NOT_FOUND:
        case SSH_KNOWN_HOSTS_UNKNOWN:
            throw FileSystemError(host + " is not in known_hosts: connect to it once with ssh, "
                                  "and verify its host key");
        case SSH_KNOWN_HOSTS_ERROR:
        default:
            throw FileSystemError("unable to verify the host key of " + host + ": " + ssh_get_error(ssh));
    }
}

inline
void SftpFileSystem::authenticate(ssh_session ssh) {
    auto rc = ssh_userauth_publickey_auto(ssh, nullptr, nullptr);
    if (rc == SSH_AUTH_SUCCESS) return;
    if (rc == SSH_AUTH_ERROR)
        throw FileSystemError(std::string{"authentication failed: "} + ssh_get_error(ssh));

    if (m_options.credentials) {
        auto creds = m_options.credentials(m_uri);
        if (creds && !creds->password.empty()) {
            rc = ssh_userauth_password(ssh, nullptr, creds->password.c_str());
            if (rc == SSH_AUTH_SUCCESS) return;
            if (rc == SSH_AUTH_ERROR)
                throw FileSystemError(std::string{"authentication failed: "} + ssh_get_error(ssh));
        }
    }

    throw FileSystemError("authentication failed for " + net::impl::authority(m_user, m_host, m_port) +
                          ": no key from ssh-agent or the key files was accepted" +
                          (m_options.credentials? ", nor a password": ""));
}

inline
int SftpFileSystem::last_status() const {
    return (mp_session && mp_session->sftp)? sftp_get_error(mp_session->sftp): SSH_FX_OK;
}

inline
void SftpFileSystem::fail() {
    auto error = impl::session_error(*mp_session);
    if (!ssh_is_connected(mp_session->ssh)) mp_session.reset();  // reconnect next time
    throw error;
}

inline
std::vector<filesystem::DirEntry> SftpFileSystem::list_directory(const path& dir) {
    auto& s = session();
    auto dir_s = dir.generic_string();
    sftp_dir p_dir = sftp_opendir(s.sftp, dir_s.c_str());
    if (p_dir == nullptr) fail();

    std::vector<DirEntry> entries;
    while (true) {
        impl::Attributes attr = sftp_readdir(s.sftp, p_dir);
        if (!attr) break;
        std::string name = attr->name;
        if (name == "." || name == "..") continue;
        bool is_dir = attr->type == SSH_FILEXFER_TYPE_DIRECTORY;
        if (attr->type == SSH_FILEXFER_TYPE_SYMLINK) {
            auto target = (dir / name).generic_string();
            impl::Attributes target_attr = sftp_stat(s.sftp, target.c_str());
            is_dir = target_attr && target_attr->type == SSH_FILEXFER_TYPE_DIRECTORY;
        }
        entries.push_back({std::move(name), is_dir});
    }

    bool complete = sftp_dir_eof(p_dir);
    if (!complete) {
        auto error = impl::session_error(s);
        sftp_closedir(p_dir);
        if (!ssh_is_connected(s.ssh)) mp_session.reset();
        throw error;
    }
    sftp_closedir(p_dir);
    return entries;
}

inline
filesystem::FileStatus SftpFileSystem::status(const path& p) {
    auto& s = session();
    auto fpath = p.generic_string();
    impl::Attributes attr = sftp_stat(s.sftp, fpath.c_str());
    if (!attr) {
        auto status = last_status();
        if (ssh_is_connected(s.ssh) && (status == SSH_FX_NO_SUCH_FILE || status == SSH_FX_NO_SUCH_PATH))
            return {};
        fail();
    }
    bool is_dir = attr->type == SSH_FILEXFER_TYPE_DIRECTORY;
    return {true, is_dir, is_dir? 0: attr->size};
}

inline
std::unique_ptr<filesystem::InputFile> SftpFileSystem::open_read(const path& p) {
    auto& s = session();
    auto fpath = p.generic_string();
    sftp_file file = sftp_open(s.sftp, fpath.c_str(), O_RDONLY, 0);
    if (file == nullptr) fail();
    auto p_file = std::make_unique<impl::SftpFile>(mp_session, file);

    impl::Attributes attr = sftp_fstat(file);
    if (!attr) fail();
    if (attr->type == SSH_FILEXFER_TYPE_DIRECTORY) throw FileSystemError("Is a directory");
    return std::make_unique<filesystem::RemoteInputFile>(std::move(p_file), attr->size);
}

inline
std::unique_ptr<filesystem::OutputFile> SftpFileSystem::open_write(const path& p, bool) {
    auto& s = session();
    auto fpath = p.generic_string();
    sftp_file file = sftp_open(s.sftp, fpath.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (file == nullptr) fail();
    return std::make_unique<filesystem::RemoteOutputFile>(std::make_unique<impl::SftpFile>(mp_session, file));
}

inline
void SftpFileSystem::create_directory(const path& p) {
    auto& s = session();
    auto fpath = p.generic_string();
    if (sftp_mkdir(s.sftp, fpath.c_str(), 0755) == 0) return;

    // like std::filesystem::create_directory, an existing directory is not an error
    auto status = last_status();
    if (ssh_is_connected(s.ssh) && (status == SSH_FX_FILE_ALREADY_EXISTS || status == SSH_FX_FAILURE)) {
        impl::Attributes attr = sftp_stat(s.sftp, fpath.c_str());
        if (attr && attr->type == SSH_FILEXFER_TYPE_DIRECTORY) return;
        throw FileSystemError(impl::status_message(status));
    }
    fail();
}

inline
void SftpFileSystem::remove(const path& p) {
    auto& s = session();
    auto fpath = p.generic_string();
    impl::Attributes attr = sftp_lstat(s.sftp, fpath.c_str());
    if (!attr) {
        auto status = last_status();
        if (ssh_is_connected(s.ssh) && (status == SSH_FX_NO_SUCH_FILE || status == SSH_FX_NO_SUCH_PATH)) return;
        fail();
    }
    int rc = (attr->type == SSH_FILEXFER_TYPE_DIRECTORY)? sftp_rmdir(s.sftp, fpath.c_str())
                                                       : sftp_unlink(s.sftp, fpath.c_str());
    if (rc < 0) fail();
}

inline
void SftpFileSystem::remove_tree(const std::string& fpath) {
    auto& s = session();
    sftp_dir p_dir = sftp_opendir(s.sftp, fpath.c_str());
    if (p_dir == nullptr) fail();

    // read the whole directory before changing it
    std::vector<std::pair<std::string, bool>> children;
    while (true) {
        impl::Attributes attr = sftp_readdir(s.sftp, p_dir);
        if (!attr) break;
        std::string name = attr->name;
        if (name == "." || name == "..") continue;
        children.emplace_back(fpath + '/' + name, attr->type == SSH_FILEXFER_TYPE_DIRECTORY);  // links are not followed
    }
    bool complete = sftp_dir_eof(p_dir);
    sftp_closedir(p_dir);
    if (!complete) fail();

    for (auto& [child, is_dir] : children) {
        if (is_dir) {
            remove_tree(child);
        } else if (sftp_unlink(session().sftp, child.c_str()) < 0) {
            fail();
        }
    }

    if (sftp_rmdir(session().sftp, fpath.c_str()) < 0) fail();
}

inline
void SftpFileSystem::remove_all(const path& p) {
    auto& s = session();
    auto fpath = p.generic_string();
    impl::Attributes attr = sftp_lstat(s.sftp, fpath.c_str());
    if (!attr) {
        auto status = last_status();
        if (ssh_is_connected(s.ssh) && (status == SSH_FX_NO_SUCH_FILE || status == SSH_FX_NO_SUCH_PATH)) return;
        fail();
    }
    if (attr->type == SSH_FILEXFER_TYPE_DIRECTORY) {
        remove_tree(fpath);
    } else if (sftp_unlink(s.sftp, fpath.c_str()) < 0) {
        fail();
    }
}

inline
void SftpFileSystem::rename(const path& from, const path& to) {
    auto& s = session();
    auto from_s = from.generic_string();
    auto to_s = to.generic_string();
    if (sftp_rename(s.sftp, from_s.c_str(), to_s.c_str()) == 0) return;

    // Servers without the posix-rename extension refuse to replace a file,
    // so remove it first.  The replacement is not atomic.
    if (!ssh_is_connected(s.ssh)) fail();
    auto rename_error = impl::session_error(s);
    auto to_status = status(to);
    if (!to_status.exists || to_status.is_directory) throw rename_error;
    if (sftp_unlink(s.sftp, to_s.c_str()) < 0) fail();
    if (sftp_rename(s.sftp, from_s.c_str(), to_s.c_str()) < 0) fail();
}

} // namespace nodel::sftp
