/// @file
/// @b License: @n Apache License v2.0
/// @copyright Robert Dunnagan
#include <gtest/gtest.h>
#include <algorithm>
#include <filesystem>
#include <cstdio>
#include <fstream>
#include <limits>
#include <random>
#include <stdexcept>
#include <set>
#include <string>

#include <nodel/core.hxx>
#include <nodel/filesystem.hxx>
#include <nodel/htbl.hxx>
#include <nodel/support/Finally.hxx>

using namespace nodel;

using DB = nodel::htbl::DB;
using nodel::htbl::Pow2BlockFile;
using nodel::htbl::ObjectMap;

namespace {

const char* test_path = "test_data/test.htbl";
const char* swap_path = "test_data/test.htbl.swap";

/// Opens the test file directly, without the DataSource, creating the table
/// if needed.  The file must not be open through a DB at the same time.
template <class Func>
void with_map(Func&& func) {
    Pow2BlockFile file{test_path};
    if (file.root().is_null())
        file.set_root(ObjectMap::create(file, htbl::default_page_size));
    ObjectMap map{file, file.root()};
    func(map);
}

void build_db() {
    with_map([] (ObjectMap& map) {
        map.put(Key{false}, Object{false});
        map.put(Key{true}, Object{true});
        map.put(Key{-7}, Object{-7});
        map.put(Key{7ULL}, Object{7ULL});
        map.put(Key{3.1415926}, Object{3.1415926});
        map.put("tea"_key, Object{"tea"});
        map.put("list"_key, "[1, 2, 3]"_json);
        map.put("map"_key, "{'x': [1], 'y': [2]}"_json);
    });
}

void build_db_for_slicing() {
    with_map([] (ObjectMap& map) {
        for (int i=0; i<10000; i+=3)
            map.put(Key{i}, Object{std::to_string(i)});
    });
}

void delete_db() {
    std::filesystem::remove(test_path);
    std::filesystem::remove(swap_path);
}

std::set<std::string> key_strings(const KeyList& keys) {
    std::set<std::string> result;
    for (auto& key : keys) result.insert(key.to_str());
    return result;
}

TEST(HTableDB, Values) {
    build_db();
    Finally finally{ []() { delete_db(); } };

    Object kst = new DB(test_path, DataSource::Origin::SOURCE);
    EXPECT_EQ(kst.get(false), Object{false});
    EXPECT_EQ(kst.get(true), Object{true});
    EXPECT_EQ(kst.get(-7), Object{-7});
    EXPECT_EQ(kst.get(7UL), Object{7UL});
    EXPECT_EQ(kst.get(3.1415926), Object{3.1415926});
    EXPECT_EQ(kst.get("tea"_key), Object{"tea"});
    EXPECT_EQ(kst.get("list"_key).to_json(), "[1, 2, 3]");
    EXPECT_EQ(kst.get("map"_key).to_json(), json::parse("{'x': [1], 'y': [2]}").to_json());
    EXPECT_TRUE(kst.get("missing"_key) == nil);
}

TEST(HTableDB, CanonicalKeys) {
    build_db();
    Finally finally{ []() { delete_db(); } };

    // Keys that compare equal are the same key.
    Object kst = new DB(test_path, DataSource::Origin::SOURCE);
    EXPECT_EQ(kst.get(1), Object{true});
    EXPECT_EQ(kst.get(0.0), Object{false});
    EXPECT_EQ(kst.get(7), Object{7ULL});
}

TEST(HTableDB, Save) {
    build_db();
    Finally finally{ []() { delete_db(); } };

    Object kst = new DB(test_path, DataSource::Origin::SOURCE);
    kst.set("tmp_1"_key, "tmp_1");
    kst.set("tmp_2"_key, json::parse("[1, 2]"));
    kst.save();

    // A second DB on the same file, while the first is still open.
    Object kst_2 = new DB(test_path, DataSource::Origin::SOURCE);
    EXPECT_EQ(kst_2.get("tmp_1"_key), "tmp_1");
    EXPECT_EQ(kst_2.get("tmp_2"_key).to_json(), "[1, 2]");

    kst_2.del("tmp_1"_key);
    kst_2.del("tmp_2"_key);
    kst_2.save();

    kst.reset();
    EXPECT_TRUE(kst.get("tmp_1"_key) == nil);
    EXPECT_TRUE(kst.get("tmp_2"_key) == nil);
    EXPECT_EQ(kst.get("tea"_key), "tea");
}

TEST(HTableDB, FailedUpdateLeavesFileUnchanged) {
    build_db();
    Finally finally{ []() { delete_db(); } };

    auto& fm = htbl::FileManager::get_instance();
    auto p_entry = fm.open(test_path);
    Finally close{ [&] () { fm.close(p_entry); } };

    EXPECT_THROW(p_entry->update([] (ObjectMap& m) {
        m.remove("tea"_key);
        for (int i=0; i<1000; ++i)
            m.put(Key{i + 1000}, Object{i});
        throw std::runtime_error("simulated failure");
    }, false), std::runtime_error);

    EXPECT_FALSE(std::filesystem::exists(swap_path));
    EXPECT_EQ(p_entry->map.size(), 8UL);
    EXPECT_EQ(*p_entry->map.get("tea"_key), "tea");
    EXPECT_FALSE(p_entry->map.get(Key{1000}).has_value());
    p_entry->file.validate();

    // The entry is still usable after the failure.
    p_entry->update([] (ObjectMap& m) { m.put("x"_key, Object{1}); }, true);
    EXPECT_EQ(*p_entry->map.get("x"_key), 1);
}

TEST(HTableDB, SaveReplacesStaleSwapFile) {
    build_db();
    Finally finally{ []() { delete_db(); } };

    // A swap file left behind by a crash during a save.
    {
        std::ofstream stale{swap_path};
        stale << "stale";
    }

    {
        Object kst = new DB(test_path, DataSource::Origin::SOURCE);
        kst.set("tmp"_key, "tmp");
        kst.del("tea"_key);
        kst.save();
        EXPECT_FALSE(std::filesystem::exists(swap_path));
    }

    Pow2BlockFile file{test_path};
    file.validate();
    ObjectMap map{file, file.root()};
    EXPECT_EQ(*map.get("tmp"_key), "tmp");
    EXPECT_FALSE(map.get("tea"_key).has_value());
}

TEST(HTableDB, OpenGivesRootlessFileATableBySwap) {
    delete_db();
    Finally finally{ []() { delete_db(); } };

    // A valid block file with no root block.
    { Pow2BlockFile file{test_path}; }
    {
        Pow2BlockFile file{test_path};
        EXPECT_TRUE(file.root().is_null());
    }

    {
        Object kst = new DB(test_path, DataSource::Origin::SOURCE);
        EXPECT_EQ(kst.size(), 0UL);
        kst.set("x"_key, 1);
        kst.save();
    }
    EXPECT_FALSE(std::filesystem::exists(swap_path));

    Pow2BlockFile file{test_path};
    file.validate();
    ASSERT_FALSE(file.root().is_null());
    ObjectMap map{file, file.root()};
    EXPECT_EQ(*map.get("x"_key), 1);
}

TEST(HTableDB, SaveWithSyncOption) {
    build_db();
    Finally finally{ []() { delete_db(); } };

    {
        Object kst = new DB(test_path, DataSource::Origin::SOURCE);
        kst.set("tmp"_key, "tmp");
        kst.save("{'sync': true}"_json);
        EXPECT_FALSE(kst.is_unsaved());
    }

    Object kst = new DB(test_path, DataSource::Origin::SOURCE);
    EXPECT_EQ(kst.get("tmp"_key), "tmp");
}

TEST(HTableDB, Reopen) {
    Finally finally{ []() { delete_db(); } };

    {
        Object kst = new DB(test_path, DataSource::Origin::SOURCE);
        for (int i=0; i<1000; ++i)
            kst.set(Key{i}, Object{std::to_string(i)});
        kst.set("map"_key, "{'x': [1, {'y': 2}]}"_json);
        kst.save();
    }

    {
        Pow2BlockFile file{test_path};
        file.validate();
        ObjectMap map{file, file.root()};
        EXPECT_EQ(map.size(), 1001UL);
    }

    Object kst = new DB(test_path, DataSource::Origin::SOURCE);
    for (int i=0; i<1000; ++i)
        ASSERT_EQ(kst.get(i), std::to_string(i));
    EXPECT_EQ(kst.get("map"_key).to_json(), json::parse("{'x': [1, {'y': 2}]}").to_json());
}

TEST(HTableDB, IterKeys) {
    build_db();
    Finally finally{ []() { delete_db(); } };

    Object kst = new DB(test_path, DataSource::Origin::SOURCE);
    KeyList keys;
    for (auto& key : kst.iter_keys()) {
        keys.push_back(key);
    }

    EXPECT_EQ(keys.size(), 8UL);
    // bool keys are canonicalized to Int
    std::set<std::string> expect{"0", "1", "-7", "7", Key{3.1415926}.to_str(), "list", "map", "tea"};
    EXPECT_EQ(key_strings(keys), expect);
}

TEST(HTableDB, IterValues) {
    build_db();
    Finally finally{ []() { delete_db(); } };

    Object kst = new DB(test_path, DataSource::Origin::SOURCE);
    std::set<std::string> values;
    size_t count = 0;
    for (auto& value : kst.iter_values()) {
        values.insert(value.to_json());
        ++count;
    }

    EXPECT_EQ(count, 8UL);
    std::set<std::string> expect{
        "false", "true", "-7", Object{7ULL}.to_json(), Object{3.1415926}.to_json(), "\"tea\"",
        "[1, 2, 3]", R"({"x": [1], "y": [2]})"
    };
    EXPECT_EQ(values, expect);
}

TEST(HTableDB, IterItems) {
    build_db();
    Finally finally{ []() { delete_db(); } };

    Object kst = new DB(test_path, DataSource::Origin::SOURCE);
    ItemList items;
    for (auto& item : kst.iter_items()) {
        items.push_back(item);
    }

    EXPECT_EQ(items.size(), 8UL);
    for (auto& [key, value] : items) {
        if (key == "list")         EXPECT_EQ(value.to_str(), "[1, 2, 3]");
        else if (key == -7)        EXPECT_EQ(value, -7);
        else if (key == 3.1415926) EXPECT_EQ(value, 3.1415926);
        else if (key == 1)         EXPECT_EQ(value, true);
    }
}

TEST(HTableDB, IterKeysSlice) {
    build_db_for_slicing();
    Finally finally{ []() { delete_db(); } };

    Object kst = new DB(test_path, DataSource::Origin::SOURCE);
    std::vector<Int> found;
    Slice slice{Endpoint{7500}, Endpoint{7510}};
    for (auto& key : kst.iter_keys(slice))
        found.push_back(key.as<Int>());

    std::sort(found.begin(), found.end());
    EXPECT_EQ(found, (std::vector<Int>{7500, 7503, 7506, 7509}));
}

TEST(HTableDB, IterValuesSlice) {
    build_db_for_slicing();
    Finally finally{ []() { delete_db(); } };

    Object kst = new DB(test_path, DataSource::Origin::SOURCE);
    std::vector<std::string> found;
    Slice slice{Endpoint{7500}, Endpoint{7510}};
    for (auto& val : kst.iter_values(slice))
        found.push_back(val.as<String>());

    std::sort(found.begin(), found.end());
    EXPECT_EQ(found, (std::vector<std::string>{"7500", "7503", "7506", "7509"}));
}

TEST(HTableDB, IterItemsSlice) {
    build_db_for_slicing();
    Finally finally{ []() { delete_db(); } };

    Object kst = new DB(test_path, DataSource::Origin::SOURCE);
    std::vector<Int> found;
    Slice slice{Endpoint{7500}, Endpoint{7510}};
    for (auto& item : kst.iter_items(slice)) {
        EXPECT_EQ(item.first.to_str(), item.second);
        found.push_back(item.first.as<Int>());
    }

    std::sort(found.begin(), found.end());
    EXPECT_EQ(found, (std::vector<Int>{7500, 7503, 7506, 7509}));
}

TEST(HTableDB, BindNewUnsavedDB) {
    Finally finally{ []() { delete_db(); } };

    nodel::htbl::configure();

    {
        Object data = "{'x': 1, 'y': 2}"_json;
        Object db = nodel::bind(String{"htbl://?perm=rw&path="} + test_path, data);
        size_t count = 0;
        for (auto& key : db.iter_keys()) {
            (void)key;
            ++count;
        }
        EXPECT_EQ(count, 0UL);  // nothing in the file until saved
        db.save();
    }

    Object db = new DB(test_path, DataSource::Origin::SOURCE);
    EXPECT_EQ(db.get("x"_key), 1);
    EXPECT_EQ(db.get("y"_key), 2);
}

TEST(HTableDB, FilesystemIntegration) {
    build_db();
    Finally finally{ []() { delete_db(); } };

    using namespace nodel::filesystem;
    auto wd = std::filesystem::current_path() / "test_data";

    Ref<Registry> r_reg = new nodel::filesystem::Registry{default_registry()};
    r_reg->associate<DB>(".htbl");

    Object test_data = new Directory(r_reg, wd, DataSource::Origin::SOURCE);
    ASSERT_TRUE(test_data.get("test.htbl"_key) != nil);
    ASSERT_TRUE(test_data.get("test.htbl"_key).data_source<DB>() != nullptr);
    EXPECT_EQ(test_data.get("test.htbl"_key).get("tea"_key), "tea");
}

// Page size

/// The page size of the table in the test file.
uint64_t file_page_size() {
    Pow2BlockFile file{test_path};
    return ObjectMap{file, file.root()}.table().page_size();
}

TEST(HTableDB, PageSize) {
    delete_db();
    Finally finally{ []() { delete_db(); } };

    {
        Object db = new DB(test_path, DataSource::Origin::SOURCE);
        db.set("x"_key, 1);
        db.save();
    }
    EXPECT_EQ(file_page_size(), htbl::default_page_size);
    delete_db();

    {
        auto p_db = new DB(DataSource::Origin::SOURCE);
        p_db->set_page_size(512);
        Object db = p_db;
        p_db->configure(URI{String{"htbl://?perm=rw&path="} + test_path});
        db.set("x"_key, 1);
        db.save();
    }
    EXPECT_EQ(file_page_size(), 512u);
    Object db = new DB(test_path, DataSource::Origin::SOURCE);
    EXPECT_EQ(db.get("x"_key), 1);
}

TEST(HTableDB, ConfigurePageSize) {
    delete_db();
    Finally finally{ []() { delete_db(); nodel::htbl::configure(); } };

    nodel::htbl::Options options;
    options.page_size = 8192;
    nodel::htbl::configure(options);
    {
        Object db = nodel::bind(String{"htbl://?perm=rw&path="} + test_path, "{'x': 1}"_json);
        EXPECT_NE(db.data_source<DB>(), nullptr);
        db.save();
    }
    EXPECT_EQ(file_page_size(), 8192u);
    Object db = new DB(test_path, DataSource::Origin::SOURCE);
    EXPECT_EQ(db.get("x"_key), 1);

    options.page_size = 0;
    EXPECT_THROW(nodel::htbl::configure(options), std::invalid_argument);
    options.page_size = 1000;
    EXPECT_THROW(nodel::htbl::configure(options), std::invalid_argument);
}

TEST(HTableDB, UriPageSize) {
    delete_db();
    Finally finally{ []() { delete_db(); } };
    nodel::htbl::configure();

    auto uri = String{"htbl://?perm=rw&path="} + test_path;
    {
        Object db = nodel::bind(uri + "&page_size=1024", "{'x': 1, 'y': 2, 'z': 3}"_json);
        db.save();
    }
    EXPECT_EQ(file_page_size(), 1024u);

    // an existing file keeps its own page size
    {
        Object db = nodel::bind(uri + "&page_size=65536");
        EXPECT_EQ(db.get("x"_key), 1);
        db.set("w"_key, 0);
        db.save();
    }
    EXPECT_EQ(file_page_size(), 1024u);

    EXPECT_THROW(nodel::bind(uri + "&page_size=0"), std::invalid_argument);
    EXPECT_THROW(nodel::bind(uri + "&page_size=-1"), std::invalid_argument);
    EXPECT_THROW(nodel::bind(uri + "&page_size=four"), std::invalid_argument);
    EXPECT_THROW(nodel::bind(uri + "&page_size=1000"), std::invalid_argument);
    EXPECT_THROW(nodel::bind(uri + "&page_size=128"), std::invalid_argument);
}


// Auto defragmentation

/// Builds a fragmented test file: 100 small entries, then 1000 large
/// entries which are removed, leaving free blocks at the end of the file.
void build_fragmented_db() {
    with_map([] (ObjectMap& map) {
        for (int i = 0; i < 100; ++i)
            map.put(Key{i}, Object{std::to_string(i)});
        for (int i = 100; i < 1100; ++i)
            map.put(Key{i}, Object{std::string(1000, 'x')});
        for (int i = 100; i < 1100; ++i)
            map.remove(Key{i});
    });
}

/// Returns the fragmentation of the test file, which must not be open.
double file_fragmentation() {
    Pow2BlockFile file{test_path};
    return file.fragmentation();
}

/// Expects the small entries written by build_fragmented_db.
void expect_fragmented_db_data(const Object& db) {
    for (int i = 0; i < 100; ++i)
        EXPECT_EQ(db.get(i), std::to_string(i)) << "key " << i;
    EXPECT_TRUE(db.get(100) == nil);
}

TEST(HTableDB, AutoDefragDisabledByDefault) {
    delete_db();
    Finally finally{ []() { delete_db(); } };
    build_fragmented_db();
    auto size = std::filesystem::file_size(test_path);
    ASSERT_GT(file_fragmentation(), 0.5);

    {
        Object db = new DB(test_path, DataSource::Origin::SOURCE);
        expect_fragmented_db_data(db);
    }
    EXPECT_EQ(std::filesystem::file_size(test_path), size);
}

TEST(HTableDB, AutoDefragAboveRatio) {
    delete_db();
    Finally finally{ []() { delete_db(); } };
    build_fragmented_db();
    auto size = std::filesystem::file_size(test_path);
    auto fragmentation = file_fragmentation();

    {
        auto p_db = new DB(test_path, DataSource::Origin::SOURCE);
        p_db->set_auto_defrag_ratio(fragmentation / 2);
        Object db = p_db;
        expect_fragmented_db_data(db);
        EXPECT_LT(std::filesystem::file_size(test_path), size);
    }
    EXPECT_LT(file_fragmentation(), fragmentation);
    EXPECT_FALSE(std::filesystem::exists(swap_path));

    Object db = new DB(test_path, DataSource::Origin::SOURCE);
    expect_fragmented_db_data(db);
}

TEST(HTableDB, AutoDefragAtOrBelowRatio) {
    delete_db();
    Finally finally{ []() { delete_db(); } };
    build_fragmented_db();
    auto size = std::filesystem::file_size(test_path);
    auto fragmentation = file_fragmentation();

    for (double ratio : {fragmentation, std::min(1.0, fragmentation + 0.01)}) {
        auto p_db = new DB(test_path, DataSource::Origin::SOURCE);
        p_db->set_auto_defrag_ratio(ratio);
        Object db = p_db;
        expect_fragmented_db_data(db);
        EXPECT_EQ(std::filesystem::file_size(test_path), size) << "ratio " << ratio;
    }
}

TEST(HTableDB, AutoDefragSkipsOpenFile) {
    delete_db();
    Finally finally{ []() { delete_db(); } };
    build_fragmented_db();
    auto size = std::filesystem::file_size(test_path);

    Object db_1 = new DB(test_path, DataSource::Origin::SOURCE);
    expect_fragmented_db_data(db_1);

    auto p_db = new DB(test_path, DataSource::Origin::SOURCE);
    p_db->set_auto_defrag_ratio(0.01);
    Object db_2 = p_db;
    expect_fragmented_db_data(db_2);
    EXPECT_EQ(std::filesystem::file_size(test_path), size);
}

TEST(HTableDB, AutoDefragOfNewFile) {
    delete_db();
    Finally finally{ []() { delete_db(); } };

    auto p_db = new DB(test_path, DataSource::Origin::SOURCE);
    p_db->set_auto_defrag_ratio(0.01);
    Object db = p_db;
    db.set("x"_key, 1);
    db.save();
    db.reset();
    EXPECT_EQ(db.get("x"_key), 1);
}

TEST(HTableDB, ConfigureAutoDefragRatio) {
    delete_db();
    Finally finally{ []() { delete_db(); nodel::htbl::configure(); } };
    build_fragmented_db();
    auto size = std::filesystem::file_size(test_path);

    nodel::htbl::Options options;
    options.auto_defrag_ratio = 0.01;
    nodel::htbl::configure(options);
    {
        Object db = nodel::bind(String{"htbl://?perm=rw&path="} + test_path);
        expect_fragmented_db_data(db);
    }
    EXPECT_LT(std::filesystem::file_size(test_path), size);

    options.auto_defrag_ratio = -0.5;
    EXPECT_THROW(nodel::htbl::configure(options), std::invalid_argument);
    options.auto_defrag_ratio = std::numeric_limits<double>::quiet_NaN();
    EXPECT_THROW(nodel::htbl::configure(options), std::invalid_argument);
}

TEST(HTableDB, UriAutoDefragRatio) {
    delete_db();
    Finally finally{ []() { delete_db(); } };
    nodel::htbl::configure();
    build_fragmented_db();
    auto size = std::filesystem::file_size(test_path);

    auto uri = String{"htbl://?perm=rw&path="} + test_path;
    {
        Object db = nodel::bind(uri + "&auto_defrag_ratio=0");
        expect_fragmented_db_data(db);
    }
    EXPECT_EQ(std::filesystem::file_size(test_path), size);
    {
        Object db = nodel::bind(uri + "&auto_defrag_ratio=0.01");
        expect_fragmented_db_data(db);
    }
    EXPECT_LT(std::filesystem::file_size(test_path), size);

    EXPECT_THROW(nodel::bind(uri + "&auto_defrag_ratio=-1"), std::invalid_argument);
    EXPECT_THROW(nodel::bind(uri + "&auto_defrag_ratio=half"), std::invalid_argument);
    EXPECT_THROW(nodel::bind(uri + "&auto_defrag_ratio=0.5x"), std::invalid_argument);
    EXPECT_THROW(nodel::bind(uri + "&auto_defrag_ratio=nan"), std::invalid_argument);
    EXPECT_THROW(nodel::bind(uri + "&auto_defrag_ratio=inf"), std::invalid_argument);
}

bool file_is_defragmented() {
    Pow2BlockFile file{test_path};
    return file.is_defragmented();
}

TEST(HTableDB, DefragmentedFlag) {
    delete_db();
    Finally finally{ []() { delete_db(); } };
    build_fragmented_db();
    EXPECT_FALSE(file_is_defragmented());

    Pow2BlockFile{}.defragment(test_path);
    EXPECT_TRUE(file_is_defragmented());

    // Reading leaves the flag set.
    {
        Object db = new DB(test_path, DataSource::Origin::SOURCE);
        expect_fragmented_db_data(db);
        db.save();  // nothing to save
    }
    EXPECT_TRUE(file_is_defragmented());

    // Saving a write clears it.
    {
        Object db = new DB(test_path, DataSource::Origin::SOURCE);
        db.set(0, "zero");
        db.save();
    }
    EXPECT_FALSE(file_is_defragmented());

    // So does saving a delete.
    Pow2BlockFile{}.defragment(test_path);
    {
        Object db = new DB(test_path, DataSource::Origin::SOURCE);
        db.del(1);
        db.save();
    }
    EXPECT_FALSE(file_is_defragmented());

    // An auto defragmentation sets it.
    {
        auto p_db = new DB(test_path, DataSource::Origin::SOURCE);
        p_db->set_auto_defrag_ratio(0.01);
        Object db = p_db;
        EXPECT_EQ(db.get(0), "zero");
    }
    EXPECT_TRUE(file_is_defragmented());
}

TEST(HTableDB, AutoDefragSkipsDefragmentedFile) {
    delete_db();
    Finally finally{ []() { delete_db(); } };
    build_fragmented_db();

    // Free a block in the middle of the file, so that it is still
    // fragmented after defragmentation.
    with_map([] (ObjectMap& map) { map.remove(Key{50}); });
    Pow2BlockFile{}.defragment(test_path);
    auto fragmentation = file_fragmentation();
    ASSERT_GT(fragmentation, 0.0);
    ASSERT_TRUE(file_is_defragmented());

    // A defragmentation would discard the stale swap file (see
    // Pow2BlockFile::swap_save), so it shows that none was done.
    std::ofstream{swap_path} << "stale";
    {
        auto p_db = new DB(test_path, DataSource::Origin::SOURCE);
        p_db->set_auto_defrag_ratio(fragmentation / 2);
        Object db = p_db;
        EXPECT_EQ(db.get(0), "0");
    }
    EXPECT_TRUE(std::filesystem::exists(swap_path));
}

/// The string stored for entry @p index in the fragmentation test, of
/// @p length bytes.
std::string frag_value(size_t index, uint16_t length) {
    return std::string(length, char('a' + index % 26));
}

/// Fragments a table by repeatedly saving random updates, logging the
/// fragmentation after each save, then defragments it and checks that the
/// file shrinks and the data is unchanged.
/// - The keys are distinct random strings of 1 to 1024 bytes.
/// - Blocks are never split or coalesced, so updates drawn from a fixed size
///   distribution just reuse the freed blocks.  To fragment the file, the
///   value sizes grow in the first half of the rounds, stranding the freed
///   small blocks, and shrink in the second half, stranding the large ones.
TEST(HTableDB, Fragmentation) {
    delete_db();
    Finally finally{ []() { delete_db(); } };

    constexpr size_t   entry_count    = 10'000;
    constexpr int      round_count    = 20;
    constexpr int      update_count   = 1'000;
    constexpr uint16_t max_key_length = 1024;
    constexpr uint16_t small_length   = 100;
    constexpr uint16_t large_length   = 1000;

    std::mt19937 rng{12345};
    std::uniform_int_distribution<size_t>   pick_index{0, entry_count - 1};
    std::uniform_int_distribution<uint16_t> pick_key_length{1, max_key_length};
    std::uniform_int_distribution<int>      pick_char{'!', '~'};
    std::uniform_int_distribution<uint16_t> pick_small{1, small_length};
    std::uniform_int_distribution<uint16_t> pick_large{small_length + 1, large_length};

    std::vector<std::string> keys;
    std::set<std::string> key_set;
    while (keys.size() < entry_count) {
        std::string key(pick_key_length(rng), ' ');
        for (auto& c : key) c = char(pick_char(rng));
        if (key_set.insert(key).second)
            keys.push_back(std::move(key));
    }
    std::vector<uint16_t> lengths(entry_count);

    {
        Object db = new DB(test_path, DataSource::Origin::SOURCE);
        for (size_t i = 0; i < entry_count; ++i) {
            lengths[i] = pick_small(rng);
            db.set(Key{keys[i]}, frag_value(i, lengths[i]));
        }
        db.save();
    }
    std::printf("initial: size=%llu fragmentation=%.4f\n",
                (unsigned long long)std::filesystem::file_size(test_path), file_fragmentation());

    for (int round = 1; round <= round_count; ++round) {
        bool grow = round <= round_count / 2;
        {
            Object db = new DB(test_path, DataSource::Origin::SOURCE);
            for (int u = 0; u < update_count; ++u) {
                auto i = pick_index(rng);
                lengths[i] = grow? pick_large(rng): pick_small(rng);
                db.set(Key{keys[i]}, frag_value(i, lengths[i]));
            }
            db.save();
        }
        std::printf("round %2d: size=%llu fragmentation=%.4f\n", round,
                    (unsigned long long)std::filesystem::file_size(test_path), file_fragmentation());
    }

    auto fragmented_size = std::filesystem::file_size(test_path);
    auto fragmentation   = file_fragmentation();
    EXPECT_GT(fragmentation, 0.0);

    {
        Pow2BlockFile file;
        file.defragment(test_path);
    }

    auto defragmented_size = std::filesystem::file_size(test_path);
    std::printf("defragmented: size=%llu (was %llu) fragmentation=%.4f (was %.4f)\n",
                (unsigned long long)defragmented_size, (unsigned long long)fragmented_size,
                file_fragmentation(), fragmentation);
    EXPECT_LT(defragmented_size, fragmented_size);
    EXPECT_LT(file_fragmentation(), fragmentation);

    with_map([&] (ObjectMap& map) {
        EXPECT_EQ(map.size(), uint64_t(entry_count));
        for (size_t i = 0; i < entry_count; ++i) {
            auto value = map.get(Key{keys[i]});
            ASSERT_TRUE(value.has_value()) << "entry " << i;
            ASSERT_EQ(value->to_str(), frag_value(i, lengths[i])) << "entry " << i;
        }
    });
}

} // end namespace
