/// @file
/// @b License: @n Apache License v2.0
/// @copyright Robert Dunnagan
#include <gtest/gtest.h>
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <set>
#include <string>

#include <nodel/core.hxx>
#include <nodel/filesystem.hxx>
#include <nodel/htable.hxx>
#include <nodel/support/Finally.hxx>

using namespace nodel;

using DB = nodel::htable::DB;
using nodel::htable::Pow2BlockFile;
using nodel::htable::ObjectMap;

namespace {

const char* test_path = "test_data/test.htbl";
const char* swap_path = "test_data/test.htbl.swap";

/// Opens the test file directly, without the DataSource, creating the table
/// if needed.  The file must not be open through a DB at the same time.
template <class Func>
void with_map(Func&& func) {
    Pow2BlockFile file{test_path};
    if (file.root().is_null())
        file.set_root(ObjectMap::create(file, htable::default_page_size));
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

    auto& fm = htable::FileManager::get_instance();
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

    nodel::htable::configure();

    {
        Object data = "{'x': 1, 'y': 2}"_json;
        Object db = nodel::bind(String{"htable://?perm=rw&path="} + test_path, data);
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
    EXPECT_EQ(file_page_size(), htable::default_page_size);
    delete_db();

    {
        auto p_db = new DB(DataSource::Origin::SOURCE);
        p_db->set_page_size(512);
        Object db = p_db;
        p_db->configure(URI{String{"htable://?perm=rw&path="} + test_path});
        db.set("x"_key, 1);
        db.save();
    }
    EXPECT_EQ(file_page_size(), 512u);
    Object db = new DB(test_path, DataSource::Origin::SOURCE);
    EXPECT_EQ(db.get("x"_key), 1);
}

TEST(HTableDB, ConfigurePageSize) {
    delete_db();
    Finally finally{ []() { delete_db(); nodel::htable::configure(); } };

    nodel::htable::Options options;
    options.page_size = 8192;
    nodel::htable::configure(options);
    {
        Object db = nodel::bind(String{"htable://?perm=rw&path="} + test_path, "{'x': 1}"_json);
        EXPECT_NE(db.data_source<DB>(), nullptr);
        db.save();
    }
    EXPECT_EQ(file_page_size(), 8192u);
    Object db = new DB(test_path, DataSource::Origin::SOURCE);
    EXPECT_EQ(db.get("x"_key), 1);

    options.page_size = 0;
    EXPECT_THROW(nodel::htable::configure(options), std::invalid_argument);
    options.page_size = 1000;
    EXPECT_THROW(nodel::htable::configure(options), std::invalid_argument);
}

TEST(HTableDB, UriPageSize) {
    delete_db();
    Finally finally{ []() { delete_db(); } };
    nodel::htable::configure();

    auto uri = String{"htable://?perm=rw&path="} + test_path;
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

} // end namespace
