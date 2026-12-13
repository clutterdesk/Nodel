/// @file
/// @b License: @n Apache License v2.0
/// @copyright Robert Dunnagan
#include <gtest/gtest.h>
#include <fmt/format.h>
#include <nodel/core.hxx>
#include <filesystem>

#include <nodel/support/Finally.hxx>
#include <nodel/filesystem.hxx>

using namespace nodel;
using namespace nodel::filesystem;


struct TestFilesystemAlien : public Alien
{
    TestFilesystemAlien(const std::string& data) : buf{data} {}

    std::unique_ptr<Alien> clone() override { return std::make_unique<TestFilesystemAlien>(buf); }
    String to_str() const override { return buf; }
    String to_json(int indent) const override { return '"' + buf + '"'; }

    std::string buf;
};


TEST(Filesystem, IsFsobj) {
    auto path = std::filesystem::current_path() / "test_data";
    Object test_data = new Directory(new Registry{default_registry()}, path, DataSource::Origin::SOURCE);
    EXPECT_TRUE(is_fs(test_data));
    EXPECT_TRUE(is_fs(test_data.get("more"_key)));
    EXPECT_TRUE(is_fs(test_data.get("example.json"_key)));
    EXPECT_TRUE(is_fs(test_data.get("example.txt"_key)));
    EXPECT_TRUE(is_fs(test_data.get("more"_key).get("example.csv"_key)));
}

TEST(Filesystem, IsDir) {
    auto path = std::filesystem::current_path() / "test_data";
    Object test_data = new Directory(new Registry{default_registry()}, path, DataSource::Origin::SOURCE);
    EXPECT_TRUE(is_dir(test_data));
    EXPECT_TRUE(is_dir(test_data.get("more"_key)));
    EXPECT_FALSE(is_dir(test_data.get("example.json"_key)));
    EXPECT_FALSE(is_dir(test_data.get("example.txt"_key)));
    EXPECT_FALSE(is_dir(test_data.get("more"_key).get("example.csv"_key)));
}

TEST(Filesystem, IsFile) {
    auto path = std::filesystem::current_path() / "test_data";
    Object test_data = new Directory(new Registry{default_registry()}, path, DataSource::Origin::SOURCE);
    EXPECT_FALSE(is_file(test_data));
    EXPECT_FALSE(is_file(test_data.get("more"_key)));
    EXPECT_TRUE(is_file(test_data.get("example.json"_key)));
    EXPECT_TRUE(is_file(test_data.get("example.txt"_key)));
    EXPECT_TRUE(is_file(test_data.get("more"_key).get("example.csv"_key)));
}

TEST(Filesystem, PathOfBoundObject) {
    auto path = std::filesystem::current_path() / "test_data";
    Object obj = new Directory(new Registry{default_registry()}, path, DataSource::Origin::SOURCE);
    EXPECT_EQ(filesystem::path(obj), path);
}

TEST(Filesystem, PathOfUnboundObject) {
    Object obj = "{}"_json;
    EXPECT_TRUE(filesystem::path(obj).empty());
}

TEST(Filesystem, VisitOnlyFiles) {
    auto path = std::filesystem::current_path() / "test_data";
    Object test_data = new Directory(new Registry{default_registry()}, path, DataSource::Origin::SOURCE);
    ObjectList found;
    for (const auto& file : test_data.iter_tree(is_file)) {
        EXPECT_TRUE(is_file(file));
    }
}

TEST(Filesystem, EnterOnlyDirectories) {
    auto path = std::filesystem::current_path() / "test_data";
    Object test_data = new Directory(new Registry{default_registry()}, path, DataSource::Origin::SOURCE);
    Object more = test_data.get("more"_key);
    for (const auto& file : test_data.iter_tree_if(is_dir)) {
        Object parent = file.parent();
        EXPECT_TRUE(parent == nil || parent.is(test_data) || parent.is(more));
    }
}

TEST(Filesystem, Directory) {
    auto path = std::filesystem::current_path() / "test_data";
    Object obj = new Directory(new Registry{default_registry()}, path, DataSource::Origin::SOURCE);
    EXPECT_FALSE(obj.is_unsaved());
    EXPECT_TRUE(nodel::is_map(obj));
    EXPECT_FALSE(obj.is_fully_cached());
    EXPECT_TRUE(obj.size() > 0);
}

TEST(Filesystem, DirectoryFiles) {
    auto path = std::filesystem::current_path() / "test_data";
    Object obj = new Directory(new Registry{default_registry()}, path, DataSource::Origin::SOURCE);
    EXPECT_TRUE(nodel::is_map(obj));
    EXPECT_FALSE(obj.is_fully_cached());
    EXPECT_TRUE(obj.size() > 0);

    auto example_csv = obj.get("example.csv"_key);
    EXPECT_TRUE(example_csv.parent().is(obj));
    EXPECT_TRUE(!example_csv.is_fully_cached());
    EXPECT_TRUE(example_csv.is_type<ObjectList>());
    EXPECT_TRUE(example_csv.get(7).is_type<ObjectList>());
    EXPECT_EQ(example_csv.get(7).get(2), "Peg");

    auto example_txt = obj.get("example.txt"_key);
    EXPECT_TRUE(example_txt.parent().is(obj));
    EXPECT_TRUE(!example_txt.is_fully_cached());
    EXPECT_TRUE(example_txt.is_type<String>());
    EXPECT_TRUE(example_txt.as<String>().find("boring") != std::string::npos);

    auto example = obj.get("example.json"_key);
    EXPECT_TRUE(example.parent().is(obj));
    EXPECT_TRUE(!example.is_fully_cached());
    EXPECT_TRUE(example.get("teas"_key).is_type<ObjectList>());
    EXPECT_EQ(example.get("teas"_key).get(0), "Assam");

    auto large_example_1 = obj.get("large_example_1.json"_key);
    EXPECT_FALSE(large_example_1.is_fully_cached());
    EXPECT_EQ(large_example_1.get(0).get("guid"_key), "20e19d58-d42c-4bb9-a370-204de2fc87df");
    EXPECT_TRUE(large_example_1.is_fully_cached());

    auto large_example_2 = obj.get("large_example_2.json"_key);
    EXPECT_FALSE(large_example_2.is_fully_cached());
    EXPECT_EQ(large_example_2.get("result"_key).get(-1).get("location"_key).get("city"_key), "Indianapolis");
    EXPECT_TRUE(large_example_2.is_fully_cached());
}

TEST(Filesystem, Subdirectory) {
    auto path = std::filesystem::current_path() / "test_data";
    Object test_data = new Directory(new Registry{default_registry()}, path, DataSource::Origin::SOURCE);
    EXPECT_TRUE(nodel::is_map(test_data.get("more"_key)));
    EXPECT_TRUE(test_data.get("more"_key).get("example.csv"_key).is_type<ObjectList>());
    EXPECT_TRUE(test_data.get("more"_key).get("example.csv"_key).get(-1).is_type<ObjectList>());
    EXPECT_EQ(test_data.get("more"_key).get("example.csv"_key).get(-1).get(-1), "andrew43514@gmail.comField Tags");
}

TEST(Filesystem, CreateDirectory) {
    std::string temp_dir_name = "temp_test_create";
    auto path = std::filesystem::current_path() / "test_data";

    Finally cleanup{ [&path, &temp_dir_name] () { std::filesystem::remove(path / temp_dir_name); } };

    Object test_data = new Directory(new Registry{default_registry()}, path, DataSource::Origin::SOURCE);
    test_data.set(temp_dir_name, new SubDirectory(DataSource::Origin::MEMORY));
    test_data.save();

    Object test_data_2 = new Directory(new Registry{default_registry()}, path, DataSource::Origin::SOURCE);
    EXPECT_TRUE(test_data_2.get(temp_dir_name) != nil);

    test_data.reset();
    EXPECT_TRUE(test_data.get(temp_dir_name) != nil);
}

TEST(Filesystem, DeleteDirectory) {
    std::string temp_dir_name = "temp_test_delete";
    using Mode = DataSource::Mode;
    auto path = std::filesystem::current_path() / "test_data";

    Finally cleanup{ [&path, &temp_dir_name] () { std::filesystem::remove(path / temp_dir_name); } };

    auto p_ds = new Directory(new Registry{default_registry()}, path, DataSource::Origin::SOURCE);
    p_ds->set_options({Mode::ALL});
    Object test_data = p_ds;
    test_data.set(temp_dir_name, new SubDirectory(DataSource::Origin::MEMORY));
    test_data.save();
    EXPECT_TRUE(std::filesystem::exists(path / temp_dir_name));

    p_ds = new Directory(new Registry{default_registry()}, path, DataSource::Origin::SOURCE);
    p_ds->set_options({Mode::ALL});
    Object test_data_2 = p_ds;
    EXPECT_TRUE(test_data_2.get(temp_dir_name) != nil);
    test_data_2.del(temp_dir_name);

    test_data_2.save();
    EXPECT_FALSE(std::filesystem::exists(path / temp_dir_name));

    test_data.reset();
    EXPECT_TRUE(test_data.get(temp_dir_name) == nil);
}

TEST(Filesystem, CreateJsonFile) {
    std::string new_file_name = "new_file.json";
    auto path = std::filesystem::current_path() / "test_data";

    Finally cleanup{ [&path, &new_file_name] () { std::filesystem::remove(path / new_file_name); } };

    Object test_data = new Directory(new Registry{default_registry()}, path, DataSource::Origin::SOURCE);
    Object new_file = new SerialFile(new JsonSerializer());
    new_file.set(json::parse("{'tea': 'Assam, please'}"));
    test_data.set(new_file_name, new_file);
    test_data.save();

    Object test_data_2 = new Directory(new Registry{default_registry()}, path, DataSource::Origin::SOURCE);
    EXPECT_EQ(test_data_2.get(new_file_name).get("tea"_key), "Assam, please");

    test_data.reset();
    EXPECT_EQ(test_data.get(new_file_name).get("tea"_key), "Assam, please");
}

TEST(Filesystem, CreateIndentedJsonFile) {
    std::string new_file_name = "new_file.json";
    auto path = std::filesystem::current_path() / "test_data";

    Finally cleanup{ [&path, &new_file_name] () { std::filesystem::remove(path / new_file_name); } };

    Object test_data = new Directory(new Registry{default_registry()}, path, DataSource::Origin::SOURCE);
    Object new_file = new SerialFile(new JsonSerializer());
    new_file.set(json::parse("{'tea': 'Assam, please'}"));
    test_data.set(new_file_name, new_file);
    test_data.save("{'indent': 1}"_json);

    auto json_path = path / new_file_name;
    std::ifstream file_stream(json_path);
    std::string content((std::istreambuf_iterator<char>(file_stream)), std::istreambuf_iterator<char>());
    EXPECT_EQ(content, "{\n \"tea\": \"Assam, please\"\n}");
}

TEST(Filesystem, CreateCsvFile) {
    std::string new_file_name = "new_file.csv";
    auto path = std::filesystem::current_path() / "test_data";

    Finally cleanup{ [&path, &new_file_name] () { std::filesystem::remove(path / new_file_name); } };

    Object test_data = new Directory(new Registry{default_registry()}, path, DataSource::Origin::SOURCE);
    Object new_file = new SerialFile(new CsvSerializer());
    new_file.set(0, json::parse("['a', 'b']"));
    new_file.set(1, json::parse("[0, 1]"));
    new_file.set(2, json::parse("[2, 3]"));
    test_data.set(new_file_name, new_file);
    test_data.save();

    Object test_data_2 = new Directory(new Registry{default_registry()}, path, DataSource::Origin::SOURCE);
    auto csv = test_data_2.get(new_file_name);
    EXPECT_EQ(csv.get(0).to_json(), R"(["a", "b"])");
    EXPECT_EQ(csv.get(1).to_json(), R"([0, 1])");
    EXPECT_EQ(csv.get(2).to_json(), R"([2, 3])");
}

TEST(Filesystem, UpdateJsonFile) {
    std::string new_file_name = "new_file.json";
    auto path = std::filesystem::current_path() / "test_data";

    Finally cleanup{ [&path, &new_file_name] () { std::filesystem::remove(path / new_file_name); } };

    Object test_data = new Directory(new Registry{default_registry()}, path, DataSource::Origin::SOURCE);
    Object new_file = new SerialFile(new JsonSerializer());
    new_file.set(json::parse("{'tea': 'Assam, please'}"));
    new_file = test_data.set(new_file_name, new_file);
    test_data.save();

    // verify other files not incidentally loaded during save
    for (const auto& f : test_data.iter_values()) {
        if (filesystem::path(f) != filesystem::path(new_file)) {
            auto p_ds = f.data_source<DataSource>();
            if (p_ds != nullptr)
                EXPECT_FALSE(p_ds->is_fully_cached());
        }
    }

    test_data.reset();
    new_file = test_data.get(new_file_name);
    new_file.set("tea"_key, "Assam, thanks!");
    test_data.save();

    test_data.reset();
    EXPECT_EQ(test_data.get(new_file_name).get("tea"_key), "Assam, thanks!");
}

TEST(Filesystem, SaveNewDeep1) {
    auto path = std::filesystem::current_path() / "test_data";

    Finally cleanup{ [&path] () { std::filesystem::remove_all(path / "tmp"); } };

    Object test_data = new Directory(new Registry{default_registry()}, path, DataSource::Origin::SOURCE);
    test_data.set("tmp"_key, json::parse("{'tea.txt': 'FTGFOP'}"));
    EXPECT_EQ(test_data.get("tmp['tea.txt']"_path).path().to_str(), "tmp[\"tea.txt\"]");

    test_data.save();

    Object test_data_2 = new Directory(new Registry{default_registry()}, path, DataSource::Origin::SOURCE);
    EXPECT_EQ(test_data_2.get("tmp"_key).get("tea.txt"_key), "FTGFOP");

    test_data.reset();
    EXPECT_EQ(test_data.get("tmp"_key).get("tea.txt"_key), "FTGFOP");
}

TEST(Filesystem, SaveNewDeep2) {
    auto path = std::filesystem::current_path() / "test_data";

    Finally cleanup{ [&path] () { std::filesystem::remove_all(path / "tmp"); } };

    Object test_data = nodel::bind(fmt::format("file://?path={}&perm=rw", path.string()));
    test_data.set("tmp"_key, json::parse("{}"));
    test_data.get("tmp"_key).set("tea.txt"_key, "FTGFOP");

    test_data.save();

    Object test_data_2 = nodel::bind(fmt::format("file://?path={}&perm=r", path.string()));
    EXPECT_EQ(test_data_2.get("tmp"_key).get("tea.txt"_key), "FTGFOP");

    test_data.reset();
    EXPECT_EQ(test_data.get("tmp"_key).get("tea.txt"_key), "FTGFOP");
}

TEST(Filesystem, SaveNewDeeper) {
    auto path = std::filesystem::current_path() / "test_data";

    Finally cleanup{ [&path] () { std::filesystem::remove_all(path / "tmp"); } };

    Object test_data = nodel::bind(fmt::format("file://?path={}&perm=rw", path.string()));
    test_data.set("tmp"_key, json::parse("{'dir1': {'tea.txt': 'FTGFOP'}, 'dir2': {'tea.txt': 'SFTGFOP'}}"));
    test_data.save();

    Object test_data_2 = nodel::bind(fmt::format("file://?path={}&perm=r", path.string()));
    EXPECT_EQ(test_data_2.get("tmp.dir1['tea.txt']"_path), "FTGFOP");
    EXPECT_EQ(test_data_2.get("tmp.dir2['tea.txt']"_path), "SFTGFOP");

    test_data.reset();
    EXPECT_EQ(test_data.get("tmp.dir1['tea.txt']"_path), "FTGFOP");
    EXPECT_EQ(test_data.get("tmp.dir2['tea.txt']"_path), "SFTGFOP");
}

TEST(Filesystem, CopyFileToAnotherDirectory) {
    auto path = std::filesystem::current_path() / "test_data";

    Finally cleanup{[&path] () {
        std::filesystem::remove(path / "temp" / "example.json");
        std::filesystem::remove(path / "temp");
    }};

    Object test_data = new Directory(new Registry{default_registry()}, path, DataSource::Origin::SOURCE);
    test_data.set("temp"_key, new SubDirectory(DataSource::Origin::MEMORY));
    test_data.save();

    Object test_data_2 = new Directory(new Registry{default_registry()}, path, DataSource::Origin::SOURCE);
    auto temp = test_data_2.get("temp"_key);
    temp.set("example.json"_key, test_data.get("example.json"_key));
    EXPECT_TRUE(temp.get("example.json"_key).parent().is(temp));
    test_data_2.save();

    test_data.reset();
    temp = test_data.get("temp"_key);
    EXPECT_FALSE(temp == nil);
    EXPECT_TRUE(temp.get("example.json"_key) != nil);
    EXPECT_EQ(temp.get("example.json"_key).get("favorite"_key), "Assam");
}

TEST(Filesystem, Bind) {
    Object path = bind("file://?path=."_uri);
    EXPECT_TRUE(path.get("test_data"_key) != nil);
}

TEST(Filesystem, LookupDataSourceForNewFile) {
    Object wd = bind("file://?perm=rw&path=."_uri);
    auto path = filesystem::path(wd);

    Finally cleanup{[&path] () {
        std::filesystem::remove(path / "test_data" / "dummy.txt");
    }};

    wd["test_data['dummy.txt']"_path] = "tea";
    wd.save();

    wd.reset();
    EXPECT_EQ(wd["test_data['dummy.txt']"_path], "tea");
}

TEST(Filesystem, ResolveDataSource) {
    Object wd = bind("file://?perm=rw&path=."_uri);
    auto fpath = filesystem::path(wd);

    Finally cleanup{[&fpath] () {
        std::filesystem::remove(fpath / "test_data" / "foo" / "dummy.txt");
        std::filesystem::remove(fpath / "test_data" / "foo");
    }};

    OPath path = "test_data.foo['dummy.txt']"_path;
    auto dummy = path.create(wd, "tea");
    EXPECT_EQ(dummy.key(), "dummy.txt");
    EXPECT_TRUE(has_data_source(wd["test_data.foo"_path]));
    EXPECT_TRUE(has_data_source(dummy));
    EXPECT_EQ(dummy.path().to_str(), "test_data.foo[\"dummy.txt\"]");

    wd.save();
    EXPECT_EQ(filesystem::path(dummy).string(), "./test_data/foo/dummy.txt");

    wd.reset();
    EXPECT_EQ(wd.get(path), "tea");
}

TEST(Filesystem, TraverseFullyCached) {
    Object wd = bind("file://?perm=rw&path=test_data"_uri);
    std::vector<std::string> found;
    auto enter_pred = [](const Object& obj) { return obj.is_fully_cached(); };
    for (const auto& obj : wd.iter_tree_if(enter_pred)) {
        found.push_back(filesystem::path(obj).string());
    }
    EXPECT_EQ(found.size(), 1UL);
    EXPECT_EQ(found[0], "test_data");

    found.clear();
    wd.get("['example.csv'][0]"_path);
    for (const auto& obj : wd.iter_tree_if(has_data_source, enter_pred)) {
        if (obj.path().to_str() == "more/example.csv") { FAIL(); }
        if (obj.is_fully_cached())
            found.push_back(filesystem::path(obj).string());
    }
    EXPECT_EQ(found.size(), 2UL);
    EXPECT_EQ(found[0], "test_data");
    EXPECT_EQ(found[1], "test_data/example.csv");
}

void test_invalid_file(const std::string& file_name) {
    auto path = std::filesystem::current_path() / "test_data";
    DataSource::Options options;
    options.throw_read_error = false;
    options.throw_write_error = false;
    auto p_ds = new Directory(new Registry{default_registry()}, path, DataSource::Origin::SOURCE);
    p_ds->set_options(options);
    Object test_data = p_ds;
    Object fs_obj = test_data.get(file_name);
    EXPECT_TRUE(fs_obj.is_valid());

    auto fs_obj_path = nodel::filesystem::path(fs_obj);
    std::filesystem::permissions(fs_obj_path, std::filesystem::perms::none);

    Finally reset_permissions([&fs_obj_path](){
        std::filesystem::permissions(
            fs_obj_path,
            std::filesystem::perms::owner_read | std::filesystem::perms::owner_write
            | std::filesystem::perms::group_read | std::filesystem::perms::group_write
            | std::filesystem::perms::others_read
        );
    });

    fs_obj.reset();
    EXPECT_FALSE(fs_obj.is_valid());
}

TEST(Filesystem, InvalidTextFile) {
    test_invalid_file("example.txt");
}

TEST(Filesystem, InvalidCsvFile) {
    test_invalid_file("example.csv");
}

TEST(Filesystem, InvalidJsonFile) {
    test_invalid_file("example.json");
}

TEST(Filesystem, Clear) {
    Object path = bind("file://?path=test_data&perm=rw"_uri);
    EXPECT_FALSE(path.get("example.csv"_key).is_nil());
    path.clear();
    EXPECT_TRUE(path.get("example.csv"_key).is_nil());
    path.reset();
    EXPECT_FALSE(path.get("example.csv"_key).is_nil());
}

TEST(Filesystem, OrphanedByReset) {
    Object wd = bind("file://?path=test_data&perm=rw"_uri);
    auto more = wd.get("more"_key);
    auto csv = more.get("example.csv"_key);
    auto size = csv.size();
    EXPECT_FALSE(filesystem::path(csv).empty());

    wd.reset();
    EXPECT_TRUE(filesystem::path(more).empty());
    EXPECT_TRUE(filesystem::path(csv).empty());
    EXPECT_THROW(require_path(csv), NodelException);

    // in-memory data is still readable
    EXPECT_EQ(csv.size(), size);

    // but nothing can reach the filesystem
    csv.set_unsaved(true);
    EXPECT_THROW(csv.save(), NodelException);
    EXPECT_THROW(more.set("dummy.txt"_key, "tea"), NodelException);
    more.reset();
    EXPECT_THROW(more.size(), NodelException);
}

TEST(Filesystem, TooManyPathsInURI) {
    try {
        bind("file:///?path=."_uri);
        FAIL();
    } catch (NodelException e) {
    }
}



//////////////////////////////////////////////////////////////////////////////
// FileSystem abstraction, exercised with an in-memory FileSystem
//////////////////////////////////////////////////////////////////////////////

#include <nodel/filesystem/RemoteStream.hxx>

#include <cstring>
#include <map>

namespace {

/// The files of a MemoryFileSystem, shared with its open files like a connection.
struct MemStore
{
    struct Node { bool is_dir = false; std::string data; };

    void put(const std::string& key, const std::string& data) { nodes[key] = Node{false, data}; }
    void mkdir(const std::string& key) { nodes[key] = Node{true, {}}; }
    bool has(const std::string& key) const { return nodes.find(key) != nodes.end(); }
    const std::string& data(const std::string& key) const { return nodes.at(key).data; }

    std::map<std::string, Node> nodes;
    size_t max_io = 0;        ///< if not 0, the most bytes moved by one pread or pwrite
    bool fail_read = false;   ///< inject pread failures
    bool fail_write = false;  ///< inject pwrite failures
    bool fail_list = false;   ///< inject list_directory failures
    size_t open_files = 0;
};

class MemFile : public RemoteFile
{
  public:
    MemFile(const std::shared_ptr<MemStore>& p_store, const std::string& key) : mp_store{p_store}, m_key{key} {
        ++mp_store->open_files;
    }

    ~MemFile() override { if (!m_closed) --mp_store->open_files; }

    size_t pread(uint64_t offset, char* buf, size_t size) override {
        if (mp_store->fail_read) throw FileSystemError("injected read failure");
        auto& data = mp_store->nodes.at(m_key).data;
        if (offset >= data.size()) return 0;
        size_t count = std::min<size_t>(size, data.size() - offset);
        if (mp_store->max_io > 0) count = std::min(count, mp_store->max_io);
        std::memcpy(buf, data.data() + offset, count);
        return count;
    }

    size_t pwrite(uint64_t offset, const char* buf, size_t size) override {
        if (mp_store->fail_write) throw FileSystemError("injected write failure");
        auto& data = mp_store->nodes.at(m_key).data;
        size_t count = size;
        if (mp_store->max_io > 0) count = std::min(count, mp_store->max_io);
        if (data.size() < offset + count) data.resize(offset + count);
        std::memcpy(data.data() + offset, buf, count);
        return count;
    }

    void close() override {
        if (!m_closed) --mp_store->open_files;
        m_closed = true;
    }

  private:
    std::shared_ptr<MemStore> mp_store;
    std::string m_key;
    bool m_closed = false;
};

/// A FileSystem held in memory, which reads and writes through RemoteFile,
/// like the network FileSystems.
class MemoryFileSystem : public FileSystem
{
  public:
    MemoryFileSystem(const std::shared_ptr<MemStore>& p_store, size_t buf_size) : mp_store{p_store}, m_buf_size{buf_size} {}

    std::vector<DirEntry> list_directory(const path& dir) override {
        if (mp_store->fail_list) throw FileSystemError("injected list failure");
        auto key = dir.generic_string();
        if (!is_dir(key)) throw FileSystemError("No such directory");
        std::vector<DirEntry> entries;
        for (auto& [name, node] : mp_store->nodes) {
            path fpath{name};
            if (name != key && fpath.parent_path().generic_string() == key)
                entries.push_back({fpath.filename().string(), node.is_dir});
        }
        return entries;
    }

    FileStatus status(const path& p) override {
        auto it = mp_store->nodes.find(p.generic_string());
        if (it == mp_store->nodes.end()) return {};
        return {true, it->second.is_dir, it->second.data.size()};
    }

    std::unique_ptr<InputFile> open_read(const path& p) override {
        auto key = p.generic_string();
        auto it = mp_store->nodes.find(key);
        if (it == mp_store->nodes.end() || it->second.is_dir) throw FileSystemError("No such file");
        return std::make_unique<RemoteInputFile>(std::make_unique<MemFile>(mp_store, key), it->second.data.size(), m_buf_size);
    }

    std::unique_ptr<OutputFile> open_write(const path& p, bool) override {
        auto key = p.generic_string();
        if (!is_dir(p.parent_path().generic_string())) throw FileSystemError("No such directory");
        if (is_dir(key)) throw FileSystemError("Is a directory");
        mp_store->put(key, "");
        return std::make_unique<RemoteOutputFile>(std::make_unique<MemFile>(mp_store, key), m_buf_size);
    }

    void create_directory(const path& p) override {
        auto key = p.generic_string();
        if (!is_dir(p.parent_path().generic_string())) throw FileSystemError("No such directory");
        if (mp_store->has(key) && !is_dir(key)) throw FileSystemError("File exists");
        mp_store->mkdir(key);
    }

    void remove(const path& p) override {
        auto key = p.generic_string();
        if (is_dir(key) && !list_directory(p).empty()) throw FileSystemError("Directory not empty");
        mp_store->nodes.erase(key);
    }

    void remove_all(const path& p) override {
        auto key = p.generic_string();
        auto prefix = key + '/';
        std::erase_if(mp_store->nodes, [&] (auto& item) {
            return item.first == key || item.first.starts_with(prefix);
        });
    }

    void rename(const path& from, const path& to) override {
        auto from_key = from.generic_string();
        auto it = mp_store->nodes.find(from_key);
        if (it == mp_store->nodes.end()) throw FileSystemError("No such file");
        auto node = it->second;
        mp_store->nodes.erase(it);
        mp_store->nodes[to.generic_string()] = node;
    }

    std::string describe(const path& p) const override { return "mem://" + p.generic_string(); }

  private:
    bool is_dir(const std::string& key) const {
        auto it = mp_store->nodes.find(key);
        return it != mp_store->nodes.end() && it->second.is_dir;
    }

    std::shared_ptr<MemStore> mp_store;
    size_t m_buf_size;
};

std::string read_local_file(const std::filesystem::path& fpath) {
    std::ifstream f_in{fpath, std::ios::in | std::ios::binary};
    return {std::istreambuf_iterator<char>(f_in), std::istreambuf_iterator<char>()};
}

/// Returns a store holding a copy of some of the files in test_data, under "/mem/root",
/// which does not exist on the local filesystem.  Small buffers and I/O sizes exercise
/// buffer boundaries.
std::shared_ptr<MemStore> make_mem_store(size_t max_io = 5) {
    auto test_data = std::filesystem::current_path() / "test_data";
    auto p_store = std::make_shared<MemStore>();
    p_store->max_io = max_io;
    p_store->mkdir("/");
    p_store->mkdir("/mem");
    p_store->mkdir("/mem/root");
    p_store->mkdir("/mem/root/more");
    for (auto name : {"example.json", "example.txt", "example.csv", "example.zip", "example.tgz", "more/example.csv"})
        p_store->put(std::string{"/mem/root/"} + name, read_local_file(test_data / name));
    return p_store;
}

Object mem_root(const std::shared_ptr<MemStore>& p_store, size_t buf_size = 7) {
    return new Directory(new Registry{default_registry()}, new MemoryFileSystem(p_store, buf_size),
                         "/mem/root", DataSource::Origin::SOURCE);
}

} // namespace


TEST(MemFs, ReadFiles) {
    auto p_store = make_mem_store();
    Object root = mem_root(p_store);
    EXPECT_TRUE(is_dir(root));
    EXPECT_EQ(root.size(), 6UL);
    EXPECT_TRUE(is_dir(root.get("more"_key)));
    EXPECT_EQ(root.get("['example.json'].teas[0]"_path), "Assam");
    EXPECT_TRUE(root.get("example.txt"_key).as<String>().find("boring") != std::string::npos);
    EXPECT_EQ(root.get("['example.csv'][7][2]"_path), "Peg");
    EXPECT_EQ(root.get("more['example.csv'][-1][-1]"_path), "andrew43514@gmail.comField Tags");
    EXPECT_EQ(filesystem::path(root.get("more['example.csv']"_path)).generic_string(), "/mem/root/more/example.csv");
    EXPECT_EQ(p_store->open_files, 0UL);
}

TEST(MemFs, ReadArchives) {
    auto p_store = make_mem_store();
    Object root = mem_root(p_store);
    auto zip = root.get("example.zip"_key);
    EXPECT_EQ(zip.size(), 4UL);
    EXPECT_EQ(zip.get("['example.csv'][0][0]"_path), "G46VLEQFV6ZYO9GV");
    EXPECT_EQ(zip.get("['example.json']['teas'][0]"_path), "Assam");
    EXPECT_EQ(zip.get("more['example.csv'][0][0]"_path), "ONVKX941PP5IYUYN");

    // the same tests as Tar.Read, on the compressed archive
    auto local = new Directory(new Registry{default_registry()}, std::filesystem::current_path() / "test_data",
                               DataSource::Origin::SOURCE);
    Object local_root = local;
    auto tgz = root.get("example.tgz"_key);
    auto local_tgz = local_root.get("example.tgz"_key);
    EXPECT_EQ(tgz.size(), local_tgz.size());
    EXPECT_EQ(tgz.to_json(), local_tgz.to_json());
}

TEST(MemFs, SaveNewFilesAndDirectories) {
    auto p_store = make_mem_store();
    Object root = mem_root(p_store);
    root.set("tmp"_key, "{'tea.json': {'name': 'Assam'}, 'sub': {'tea.txt': 'FTGFOP'}}"_json);
    root.save();

    EXPECT_TRUE(p_store->has("/mem/root/tmp"));
    EXPECT_TRUE(p_store->has("/mem/root/tmp/sub"));
    EXPECT_EQ(p_store->data("/mem/root/tmp/sub/tea.txt"), "FTGFOP");
    EXPECT_EQ(p_store->data("/mem/root/tmp/tea.json"), R"({"name": "Assam"})");
    EXPECT_FALSE(std::filesystem::exists("/mem"));

    Object root_2 = mem_root(p_store);
    EXPECT_EQ(root_2.get("tmp['tea.json'].name"_path), "Assam");
    EXPECT_EQ(root_2.get("tmp.sub['tea.txt']"_path), "FTGFOP");
    EXPECT_EQ(p_store->open_files, 0UL);
}

TEST(MemFs, UpdateFile) {
    auto p_store = make_mem_store();
    Object root = mem_root(p_store);
    root.set("['example.json'].favorite"_path, "Darjeeling");
    root.save();

    Object root_2 = mem_root(p_store);
    EXPECT_EQ(root_2.get("['example.json'].favorite"_path), "Darjeeling");
    EXPECT_EQ(root_2.get("['example.json'].teas[1]"_path), "Oolong");
}

TEST(MemFs, DeleteOnSave) {
    auto p_store = make_mem_store();
    Object root = mem_root(p_store);
    root.del("more"_key);
    root.del("example.txt"_key);
    root.save();

    EXPECT_FALSE(p_store->has("/mem/root/more"));
    EXPECT_FALSE(p_store->has("/mem/root/more/example.csv"));
    EXPECT_FALSE(p_store->has("/mem/root/example.txt"));
    EXPECT_TRUE(p_store->has("/mem/root/example.json"));

    Object root_2 = mem_root(p_store);
    EXPECT_EQ(root_2.size(), 4UL);
}

TEST(MemFs, ZipRoundTrip) {
    auto p_store = make_mem_store();
    Object root = mem_root(p_store);
    Object content{Object::OMAP};
    content.set("tmp['some.json']"_path, "{'tea': 'Assam'}"_json);
    content.set("other.txt"_key, "Oolong");
    root.set("tmp.zip"_key, content);
    root.save();
    EXPECT_TRUE(p_store->has("/mem/root/tmp.zip"));
    EXPECT_FALSE(p_store->has("/mem/root/tmp.zip.tmp"));

    // update one entry, so the other is copied from the original archive
    Object root_2 = mem_root(p_store);
    root_2.set("['tmp.zip']['other.txt']"_path, "Ceylon");
    root_2.save();

    Object root_3 = mem_root(p_store);
    EXPECT_EQ(root_3.get("['tmp.zip'].tmp['some.json'].tea"_path), "Assam");
    EXPECT_EQ(root_3.get("['tmp.zip']['other.txt']"_path), "Ceylon");
    EXPECT_FALSE(p_store->has("/mem/root/tmp.zip.tmp"));
}

TEST(MemFs, TarRoundTrip) {
    auto p_store = make_mem_store();
    Object root = mem_root(p_store);
    Object content{Object::OMAP};
    content.set("tmp['some.json']"_path, "{'tea': 'Assam'}"_json);
    content.set("other.txt"_key, "Oolong");
    root.set("tmp.tgz"_key, content);
    root.save();
    EXPECT_TRUE(p_store->has("/mem/root/tmp.tgz"));
    EXPECT_EQ((unsigned char)p_store->data("/mem/root/tmp.tgz")[0], 0x1f);  // gzip magic

    Object root_2 = mem_root(p_store);
    root_2.set("['tmp.tgz']['other.txt']"_path, "Ceylon");
    root_2.save();

    Object root_3 = mem_root(p_store);
    EXPECT_EQ(root_3.get("['tmp.tgz'].tmp['some.json'].tea"_path), "Assam");
    EXPECT_EQ(root_3.get("['tmp.tgz']['other.txt']"_path), "Ceylon");
    EXPECT_FALSE(p_store->has("/mem/root/tmp.tgz.tmp"));
}

TEST(MemFs, ReadError) {
    auto p_store = make_mem_store();
    p_store->fail_read = true;
    Object root = mem_root(p_store);
    try {
        root.get("['example.json'].teas"_path);
        FAIL();
    } catch (const NodelException& exc) {
        EXPECT_EQ(exception_message(exc), "injected read failure (mem:///mem/root/example.json)");
    }
}

TEST(MemFs, ReadErrorNoThrow) {
    auto p_store = make_mem_store();
    DataSource::Options options;
    options.throw_read_error = false;
    options.quiet_read = true;
    auto p_ds = new Directory(new Registry{default_registry()}, new MemoryFileSystem(p_store, 7),
                              "/mem/root", DataSource::Origin::SOURCE);
    p_ds->set_options(options);
    Object root = p_ds;
    auto json = root.get("example.json"_key);
    p_store->fail_read = true;
    EXPECT_FALSE(json.is_valid());
}

TEST(MemFs, SaveAfterFailedRead) {
    // issue #46: saving a directory whose read failed deleted the files it couldn't read
    auto p_store = make_mem_store();
    DataSource::Options options;
    options.throw_read_error = false;
    options.quiet_read = true;
    auto p_ds = new Directory(new Registry{default_registry()}, new MemoryFileSystem(p_store, 7),
                              "/mem/root", DataSource::Origin::SOURCE);
    p_ds->set_options(options);
    Object root = p_ds;

    p_store->fail_list = true;
    EXPECT_EQ(root.size(), 0UL);
    root.set("new.txt"_key, "x");
    try {
        root.save();
        FAIL() << "saved a directory whose read failed";
    } catch (const NodelException& exc) {
        EXPECT_NE(exception_message(exc).find("Not saved, because reading it failed"), std::string::npos)
            << exception_message(exc);
    }
    EXPECT_TRUE(p_store->has("/mem/root/example.json"));
    EXPECT_FALSE(p_store->has("/mem/root/new.txt"));

    // once the directory can be read, the next access reads it, and the save keeps its files
    p_store->fail_list = false;
    EXPECT_TRUE(root.get("example.json"_key) != nil);
    EXPECT_EQ(root.get("new.txt"_key), "x");
    root.save();
    EXPECT_TRUE(p_store->has("/mem/root/example.json"));
    EXPECT_TRUE(p_store->has("/mem/root/more/example.csv"));
    EXPECT_EQ(p_store->data("/mem/root/new.txt"), "x");
}

TEST(MemFs, MissingDirectory) {
    auto p_store = make_mem_store();
    Object root = new Directory(new Registry{default_registry()}, new MemoryFileSystem(p_store, 7),
                                "/mem/missing", DataSource::Origin::SOURCE);
    EXPECT_THROW(root.size(), NodelException);
}

TEST(MemFs, WriteError) {
    auto p_store = make_mem_store();
    Object root = mem_root(p_store);
    root.set("new.txt"_key, std::string(100, 'x'));
    p_store->fail_write = true;
    try {
        root.save();
        FAIL();
    } catch (const NodelException& exc) {
        EXPECT_EQ(exception_message(exc), "injected write failure (mem:///mem/root/new.txt)");
    }
    EXPECT_EQ(p_store->open_files, 0UL);
}

TEST(MemFs, BindScheme) {
    auto p_store = make_mem_store();
    register_uri_scheme("memtest", [p_store] (const URI&, DataSource::Origin origin) -> DataSource* {
        return new Directory(new Registry{default_registry()}, new MemoryFileSystem(p_store, 7), origin);
    });
    Finally finally{ [] () { remove_uri_scheme("memtest"); } };

    Object root = bind("memtest://?path=/mem/root&perm=rw"_uri);
    EXPECT_EQ(root.get("['example.json'].favorite"_path), "Assam");
    root.set("new.txt"_key, "tea");
    root.save();
    EXPECT_EQ(p_store->data("/mem/root/new.txt"), "tea");

    Object read_only = bind("memtest:///mem/root"_uri);
    EXPECT_EQ(read_only.get("new.txt"_key), "tea");
    EXPECT_THROW(read_only.set("other.txt"_key, "tea"), WriteProtect);
}


TEST(RemoteStream, SeekAndRead) {
    std::string data;
    for (int i = 0; i < 1000; ++i) data.push_back(char('a' + (i * 7) % 26));
    auto p_store = std::make_shared<MemStore>();
    p_store->max_io = 5;
    p_store->put("f", data);

    RemoteInputFile in{std::make_unique<MemFile>(p_store, "f"), data.size(), 16};
    EXPECT_EQ(in.size(), 1000UL);

    std::string all{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    EXPECT_EQ(all, data);

    for (std::streamoff pos : {0, 3, 15, 16, 17, 500, 999, 100, 2, 998}) {
        in.clear();
        in.seekg(pos);
        char buf[40];
        in.read(buf, sizeof(buf));
        auto count = in.gcount();
        EXPECT_EQ(std::string(buf, (size_t)count), data.substr((size_t)pos, sizeof(buf))) << pos;
    }

    in.clear();
    in.seekg(-10, std::ios::end);
    EXPECT_EQ(in.tellg(), std::streampos(990));
    std::string tail{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    EXPECT_EQ(tail, data.substr(990));

    in.clear();
    in.seekg(20);
    in.seekg(5, std::ios::cur);
    EXPECT_EQ(in.tellg(), std::streampos(25));
    EXPECT_EQ(in.get(), data[25]);

    in.clear();
    in.seekg(2000);
    EXPECT_EQ(in.get(), std::char_traits<char>::eof());
    EXPECT_TRUE(in.eof());
    EXPECT_FALSE(in.bad());
}

TEST(RemoteStream, ReadError) {
    auto p_store = std::make_shared<MemStore>();
    p_store->put("f", "some data");
    p_store->fail_read = true;
    RemoteInputFile in{std::make_unique<MemFile>(p_store, "f"), 9, 16};
    char buf[4];
    in.read(buf, 4);
    EXPECT_TRUE(in.bad());
    EXPECT_EQ(in.error_message(), "injected read failure");
}

TEST(RemoteStream, Write) {
    std::string data;
    for (int i = 0; i < 1000; ++i) data.push_back(char('a' + (i * 7) % 26));
    auto p_store = std::make_shared<MemStore>();
    p_store->max_io = 5;
    p_store->put("f", "");
    {
        RemoteOutputFile out{std::make_unique<MemFile>(p_store, "f"), 16};
        out << data.substr(0, 3);
        out.write(data.data() + 3, 400);
        for (size_t i = 403; i < data.size(); ++i) out.put(data[i]);
        out.close();
    }
    EXPECT_EQ(p_store->data("f"), data);
    EXPECT_EQ(p_store->open_files, 0UL);
}

TEST(RemoteStream, WriteError) {
    auto p_store = std::make_shared<MemStore>();
    p_store->put("f", "");
    RemoteOutputFile out{std::make_unique<MemFile>(p_store, "f"), 16};
    out << "tea";
    p_store->fail_write = true;
    try {
        out.close();
        FAIL();
    } catch (const FileSystemError& exc) {
        EXPECT_EQ(exception_message(exc), "injected write failure");
    }
}
