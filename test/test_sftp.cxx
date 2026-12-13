/// @file
/// @b License: @n Apache License v2.0
/// @copyright Robert Dunnagan
///
/// The Sftp tests need an SFTP server, and are skipped unless these
/// environment variables are set:
/// - NODEL_TEST_SFTP_URI: the URI of a writable directory, without a query,
///   for example "sftp://localhost/tmp/nodel".  The tests work in a new
///   subdirectory, which they remove.
/// - NODEL_TEST_SFTP_KNOWN_HOSTS (optional): a known_hosts file to use.
/// - NODEL_TEST_SFTP_IDENTITY (optional): a private key file to try.
#include <gtest/gtest.h>
#include <fmt/format.h>
#include <nodel/core.hxx>
#include <nodel/sftp.hxx>
#include <nodel/support/Finally.hxx>

#include <cstdlib>
#include <fstream>
#include <unistd.h>

using namespace nodel;

namespace {

const char* getenv_or_null(const char* name) {
    auto value = std::getenv(name);
    return (value != nullptr && *value != 0)? value: nullptr;
}

class Sftp : public ::testing::Test
{
  protected:
    void SetUp() override {
        auto uri = getenv_or_null("NODEL_TEST_SFTP_URI");
        if (uri == nullptr) GTEST_SKIP() << "NODEL_TEST_SFTP_URI is not set";
        sftp::configure(options());
        m_base = uri;
        m_dir = fmt::format("nodel_test_{}", getpid());
    }

    void TearDown() override {
        if (m_base.empty()) return;
        sftp::configure(options());
        Object base = nodel::bind(m_base + "?perm=rw");
        if (base.get(m_dir) != nil) {
            base.del(m_dir);
            base.save();
        }
    }

    static sftp::Options options() {
        sftp::Options options;
        if (auto value = getenv_or_null("NODEL_TEST_SFTP_KNOWN_HOSTS")) options.known_hosts = value;
        if (auto value = getenv_or_null("NODEL_TEST_SFTP_IDENTITY")) options.identity = value;
        return options;
    }

    /// Returns the test directory, bound with @p perm, after creating it.
    Object test_dir(const char* perm) {
        Object base = nodel::bind(m_base + "?perm=rw");
        if (base.get(m_dir) == nil) {
            base.set(m_dir, Object{Object::OMAP});
            base.save();
        }
        return nodel::bind(fmt::format("{}/{}?perm={}", m_base, m_dir, perm));
    }

    std::string m_base;
    std::string m_dir;
};

} // namespace


TEST_F(Sftp, RoundTrip) {
    Object dir = test_dir("rw");
    EXPECT_EQ(dir.size(), 0UL);
    dir.set("tea.json"_key, "{'teas': ['Assam', 'Oolong'], 'favorite': 'Assam'}"_json);
    dir.set("tea.txt"_key, "FTGFOP");
    dir.set("tea.csv"_key, "[['a', 'b'], [0, 1]]"_json);
    dir.set("sub"_key, "{'deeper': {'tea.txt': 'SFTGFOP'}}"_json);
    dir.set("tea.zip"_key, "{'in_zip.json': {'tea': 'Ceylon'}, 'd': {'in_dir.txt': 'Darjeeling'}}"_json);
    dir.set("tea.tgz"_key, "{'in_tar.json': {'tea': 'Keemun'}}"_json);
    dir.save();

    Object reread = test_dir("r");
    EXPECT_EQ(reread.size(), 6UL);
    EXPECT_EQ(reread.get("['tea.json'].teas[1]"_path), "Oolong");
    EXPECT_EQ(reread.get("tea.txt"_key), "FTGFOP");
    EXPECT_EQ(reread.get("['tea.csv']"_path).to_json(), R"([["a", "b"], [0, 1]])");
    EXPECT_EQ(reread.get("sub.deeper['tea.txt']"_path), "SFTGFOP");
    EXPECT_EQ(reread.get("['tea.zip']['in_zip.json'].tea"_path), "Ceylon");
    EXPECT_EQ(reread.get("['tea.zip'].d['in_dir.txt']"_path), "Darjeeling");
    EXPECT_EQ(reread.get("['tea.tgz']['in_tar.json'].tea"_path), "Keemun");
    EXPECT_TRUE(filesystem::is_dir(reread.get("sub"_key)));

    // update, and delete
    dir.set("['tea.json'].favorite"_path, "Oolong");
    dir.set("['tea.zip']['in_zip.json']"_path, "{'tea': 'Lapsang'}"_json);
    dir.del("sub"_key);
    dir.del("tea.txt"_key);
    dir.save();

    reread = test_dir("r");
    EXPECT_EQ(reread.size(), 4UL);
    EXPECT_EQ(reread.get("['tea.json'].favorite"_path), "Oolong");
    EXPECT_EQ(reread.get("['tea.zip']['in_zip.json'].tea"_path), "Lapsang");
    EXPECT_EQ(reread.get("['tea.zip'].d['in_dir.txt']"_path), "Darjeeling");
    EXPECT_TRUE(reread.get("sub"_key) == nil);
    EXPECT_TRUE(reread.get("tea.txt"_key) == nil);
}

TEST_F(Sftp, LargeFile) {
    std::string text;
    for (int i = 0; text.size() < 3'000'000; ++i) text += fmt::format("line {}\n", i);

    Object dir = test_dir("rw");
    dir.set("large.txt"_key, text);
    dir.save();

    Object reread = test_dir("r");
    EXPECT_EQ(reread.get("large.txt"_key).as<String>(), text);
}

TEST_F(Sftp, ReadOnlyByDefault) {
    test_dir("rw");
    Object dir = nodel::bind(fmt::format("{}/{}", m_base, m_dir));
    EXPECT_THROW(dir.set("tea.txt"_key, "Assam"), WriteProtect);
}

TEST_F(Sftp, MissingDirectory) {
    Object dir = nodel::bind(m_base + "/nodel_test_does_not_exist");
    try {
        dir.size();
        FAIL();
    } catch (const NodelException& exc) {
        EXPECT_TRUE(exception_message(exc).find("No such file") != std::string::npos) << exception_message(exc);
    }
}

TEST_F(Sftp, UnknownHostKey) {
    auto known_hosts = std::filesystem::temp_directory_path() / fmt::format("nodel_test_{}_known_hosts", getpid());
    std::ofstream{known_hosts}.close();
    Finally cleanup{ [&known_hosts] () { std::filesystem::remove(known_hosts); } };

    auto opts = options();
    opts.known_hosts = known_hosts.string();
    sftp::configure(opts);

    Object dir = nodel::bind(m_base);
    try {
        dir.size();
        FAIL();
    } catch (const NodelException& exc) {
        EXPECT_TRUE(exception_message(exc).find("is not in known_hosts") != std::string::npos) << exception_message(exc);
    }
}


//////////////////////////////////////////////////////////////////////////////
// URI handling, which needs no server
//////////////////////////////////////////////////////////////////////////////

TEST(SftpUri, Describe) {
    sftp::SftpFileSystem fs{"sftp://tea@example.com:2222/a"_uri};
    EXPECT_EQ(fs.describe("/a/b.json"), "sftp://tea@example.com:2222/a/b.json");
    EXPECT_EQ(fs.describe("rel/b.json"), "sftp://tea@example.com:2222/~/rel/b.json");
}

TEST(SftpUri, RelativePath) {
    sftp::configure();
    Object dir = nodel::bind("sftp://example.com?path=a/b"_uri);
    EXPECT_EQ(filesystem::path(dir).generic_string(), "a/b");

    Object home = nodel::bind("sftp://example.com"_uri);
    EXPECT_EQ(filesystem::path(home).generic_string(), ".");

    Object abs = nodel::bind("sftp://example.com/a/b"_uri);
    EXPECT_EQ(filesystem::path(abs).generic_string(), "/a/b");
}

TEST(SftpUri, NoHost) {
    sftp::configure();
    EXPECT_THROW(nodel::bind("sftp:///a/b"_uri), NodelException);
}

TEST(SftpUri, PasswordRejected) {
    sftp::configure();
    EXPECT_THROW(nodel::bind("sftp://tea:secret@example.com/a"_uri), NodelException);
}

TEST(SftpUri, NoNetworkDatabases) {
    // hash table files open local files directly, so they're not associated
    EXPECT_FALSE(net::default_registry().has_association("x.htb"));
    EXPECT_TRUE(net::default_registry().has_association("x.json"));
    EXPECT_TRUE(net::default_registry().has_association("x.zip"));
}
