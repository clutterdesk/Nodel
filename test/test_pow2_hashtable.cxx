/// @file
/// @b License: @n Apache License v2.0
/// @copyright Robert Dunnagan
#include <gtest/gtest.h>
#include <nodel/htable/pow2/HashTable.hxx>

#include <filesystem>
#include <string>

using namespace nodel::htable;
using nodel::htable::pow2::HashTable;

class Pow2HashTableTest : public ::testing::Test
{
  protected:
    void SetUp() override {
        auto info = ::testing::UnitTest::GetInstance()->current_test_info();
        path = std::filesystem::temp_directory_path() / (std::string{"nodel_test_pow2_hashtable_"} + info->name());
        std::filesystem::remove(path);
    }

    void TearDown() override { std::filesystem::remove(path); }

    static Entry key(const std::string& s) { return {entry_type::string, s}; }

    /// A fake value address; the table never dereferences values.
    static Pow2Addr val(uint64_t n) { return {n * 16 + 4096, 4}; }

    std::filesystem::path path;
};

TEST_F(Pow2HashTableTest, CreateEmpty) {
    Pow2BlockFile f{path};
    HashTable t{f, HashTable::create(f, 8)};
    EXPECT_EQ(t.size(), 0u);
    EXPECT_TRUE(t.empty());
    EXPECT_EQ(t.entry_count(), 8u);
    EXPECT_FALSE(t.get(key("a")).has_value());
    EXPECT_FALSE(t.remove(key("a")).has_value());
    EXPECT_THROW(HashTable::create(f, 0), BlockFileError);
}

TEST_F(Pow2HashTableTest, PutGetReplace) {
    Pow2BlockFile f{path};
    HashTable t{f, HashTable::create(f, 8)};
    EXPECT_FALSE(t.put(key("a"), val(1)).has_value());
    EXPECT_FALSE(t.put(key("b"), val(2)).has_value());
    EXPECT_FALSE(t.put(key(""), val(3)).has_value());
    EXPECT_EQ(t.size(), 3u);
    EXPECT_EQ(t.get(key("a")), val(1));
    EXPECT_EQ(t.get(key("b")), val(2));
    EXPECT_EQ(t.get(key("")), val(3));

    EXPECT_EQ(t.put(key("a"), val(10)), val(1));
    EXPECT_EQ(t.size(), 3u);
    EXPECT_EQ(t.get(key("a")), val(10));
}

TEST_F(Pow2HashTableTest, TypeDistinguishesKeys) {
    Pow2BlockFile f{path};
    HashTable t{f, HashTable::create(f, 1)};
    t.put({entry_type::string, "x"}, val(1));
    t.put({entry_type::user, "x"}, val(2));
    EXPECT_EQ(t.size(), 2u);
    EXPECT_EQ(t.get({entry_type::string, "x"}), val(1));
    EXPECT_EQ(t.get({entry_type::user, "x"}), val(2));
}

TEST_F(Pow2HashTableTest, RemoveFromChain) {
    // One hash entry, so every key is in the same list: e d c b a.
    Pow2BlockFile f{path};
    HashTable t{f, HashTable::create(f, 1)};
    for (auto s : {"a", "b", "c", "d", "e"})
        t.put(key(s), val((uint64_t)s[0]));

    EXPECT_EQ(t.remove(key("e")), val('e'));  // head
    EXPECT_EQ(t.remove(key("c")), val('c'));  // middle
    EXPECT_EQ(t.remove(key("a")), val('a'));  // tail
    EXPECT_FALSE(t.remove(key("a")).has_value());
    EXPECT_EQ(t.size(), 2u);
    EXPECT_EQ(t.get(key("b")), val('b'));
    EXPECT_EQ(t.get(key("d")), val('d'));
    EXPECT_FALSE(t.contains(key("c")));

    EXPECT_EQ(t.remove(key("b")), val('b'));
    EXPECT_EQ(t.remove(key("d")), val('d'));
    EXPECT_TRUE(t.empty());
    EXPECT_FALSE(t.get(key("d")).has_value());
    EXPECT_NO_THROW(f.validate());
}

TEST_F(Pow2HashTableTest, ManyKeys) {
    constexpr uint64_t n = 5000;
    Pow2BlockFile f{path};
    HashTable t{f, HashTable::create(f, 64)};
    for (uint64_t i = 0; i < n; ++i)
        ASSERT_FALSE(t.put(key("key" + std::to_string(i)), val(i)).has_value());
    EXPECT_EQ(t.size(), n);
    for (uint64_t i = 0; i < n; i += 2)
        ASSERT_EQ(t.remove(key("key" + std::to_string(i))), val(i));
    EXPECT_EQ(t.size(), n / 2);
    for (uint64_t i = 0; i < n; ++i) {
        auto v = t.get(key("key" + std::to_string(i)));
        if (i % 2 == 0) EXPECT_FALSE(v.has_value()) << i;
        else            EXPECT_EQ(v, val(i)) << i;
    }
    EXPECT_NO_THROW(f.validate());
}

TEST_F(Pow2HashTableTest, KeyInFile) {
    // A key that refers to the file's own data, across allocation.
    Pow2BlockFile f{path};
    HashTable t{f, HashTable::create(f, 4)};
    auto block = f.allocate(16);
    std::memcpy(block.data(), "file-key", 8);
    Entry k{entry_type::string, {static_cast<const char*>(block.data()), 8}};
    t.put(k, val(1));
    EXPECT_EQ(t.get(key("file-key")), val(1));
}

TEST_F(Pow2HashTableTest, Reopen) {
    {
        Pow2BlockFile f{path};
        auto root = HashTable::create(f, 16);
        f.set_root(root);
        HashTable t{f, root};
        for (int i = 0; i < 100; ++i)
            t.put(key(std::to_string(i)), val(i));
    }
    Pow2BlockFile f{path};
    EXPECT_NO_THROW(f.validate());
    HashTable t{f, f.root()};
    EXPECT_EQ(t.size(), 100u);
    EXPECT_EQ(t.entry_count(), 16u);
    for (int i = 0; i < 100; ++i)
        EXPECT_EQ(t.get(key(std::to_string(i))), val(i));
}

TEST_F(Pow2HashTableTest, NotATable) {
    Pow2BlockFile f{path};
    auto block = f.allocate(64);
    std::memset(block.data(), 0, 64);
    EXPECT_THROW((HashTable{f, block.get()}), BlockFileError);
    EXPECT_THROW((HashTable{f, Pow2Addr{}}), BlockFileError);
}

TEST_F(Pow2HashTableTest, Destroy) {
    Pow2BlockFile f{path};
    auto root = HashTable::create(f, 4);
    f.set_root(root);
    HashTable t{f, root};
    for (int i = 0; i < 50; ++i)
        t.put(key(std::to_string(i)), val(i));
    t.destroy();
    EXPECT_EQ(f.live_blocks(), 0u);
    EXPECT_TRUE(f.root().is_null());
    EXPECT_NO_THROW(f.validate());

    // Every block is free again, so each free list holds every block of its size.
    for (unsigned e = Pow2BlockFile::min_exponent; e <= Pow2BlockFile::max_exponent; ++e) {
        uint64_t free = 0;
        for (auto b = f.free_head(e); !b.is_null(); b = f.next_free(b)) ++free;
        EXPECT_EQ(free, f.block_count(e)) << e;
    }
}
