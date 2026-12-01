/// @file
/// @b License: @n Apache License v2.0
/// @copyright Robert Dunnagan
#include <gtest/gtest.h>
#include <nodel/htable/pow2/HashTable.hxx>

#include <filesystem>
#include <set>
#include <string>

using namespace nodel::htable;
using nodel::htable::pow2::HashTable;

namespace {

/// Every key collides, so keys can only be stored in overflow pages.
uint64_t constant_hash(const Entry&) { return 42; }

/// Hashes that agree in their low 40 bits, so separating keys would take a
/// directory far larger than the table.
uint64_t high_hash(const Entry& e) { return nodel::htable::pow2::hash(e) << 40; }

} // namespace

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

    /// The keys found by iteration, checking that none repeats.
    static std::set<std::string> keys_of(const HashTable& t) {
        std::set<std::string> keys;
        for (auto [k, v] : t)
            EXPECT_TRUE(keys.insert(std::string{k.data}).second) << k.data;
        return keys;
    }

    /// Checks that every block of the file is free.
    static void expect_all_free(const Pow2BlockFile& f) {
        EXPECT_EQ(f.live_blocks(), 0u);
        EXPECT_NO_THROW(f.validate());
        for (unsigned e = Pow2BlockFile::min_exponent; e <= Pow2BlockFile::max_exponent; ++e) {
            uint64_t free = 0;
            for (auto b = f.free_head(e); !b.is_null(); b = f.next_free(b)) ++free;
            EXPECT_EQ(free, f.block_count(e)) << e;
        }
    }

    std::filesystem::path path;
};

TEST_F(Pow2HashTableTest, CreateEmpty) {
    Pow2BlockFile f{path};
    HashTable t{f, HashTable::create(f)};
    EXPECT_EQ(t.size(), 0u);
    EXPECT_TRUE(t.empty());
    EXPECT_EQ(t.page_size(), HashTable::default_page_size);
    EXPECT_EQ(t.depth(), 0u);
    EXPECT_EQ(t.page_count(), 1u);
    EXPECT_EQ(t.begin(), t.end());
    EXPECT_FALSE(t.get(key("a")).has_value());
    EXPECT_FALSE(t.remove(key("a")).has_value());

    for (uint64_t bad : {uint64_t{0}, uint64_t{128}, uint64_t{1000}, uint64_t{1} << 25})
        EXPECT_THROW(HashTable::create(f, bad), BlockFileError) << bad;
    HashTable small{f, HashTable::create(f, 256)};
    EXPECT_EQ(small.page_size(), 256u);
}

TEST_F(Pow2HashTableTest, PutGetReplace) {
    Pow2BlockFile f{path};
    HashTable t{f, HashTable::create(f)};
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
    EXPECT_EQ(keys_of(t), (std::set<std::string>{"", "a", "b"}));
}

TEST_F(Pow2HashTableTest, TypeDistinguishesKeys) {
    Pow2BlockFile f{path};
    HashTable t{f, HashTable::create(f)};
    t.put({entry_type::string, "x"}, val(1));
    t.put({entry_type::user, "x"}, val(2));
    EXPECT_EQ(t.size(), 2u);
    EXPECT_EQ(t.get({entry_type::string, "x"}), val(1));
    EXPECT_EQ(t.get({entry_type::user, "x"}), val(2));
}

TEST_F(Pow2HashTableTest, Grows) {
    constexpr uint64_t n = 100000;
    Pow2BlockFile f{path};
    HashTable t{f, HashTable::create(f, 256)};
    for (uint64_t i = 0; i < n; ++i)
        ASSERT_FALSE(t.put(key("key" + std::to_string(i)), val(i)).has_value());
    EXPECT_EQ(t.size(), n);
    EXPECT_GT(t.page_count(), n / 16);
    EXPECT_GE(uint64_t{1} << t.depth(), t.page_count());
    EXPECT_LE(uint64_t{1} << t.depth(), 64 * t.page_count());
    EXPECT_EQ(keys_of(t).size(), n);

    for (uint64_t i = 0; i < n; i += 2)
        ASSERT_EQ(t.remove(key("key" + std::to_string(i))), val(i));
    EXPECT_EQ(t.size(), n / 2);
    for (uint64_t i = 0; i < n; ++i) {
        auto v = t.get(key("key" + std::to_string(i)));
        if (i % 2 == 0) ASSERT_FALSE(v.has_value()) << i;
        else            ASSERT_EQ(v, val(i)) << i;
    }
    EXPECT_EQ(keys_of(t).size(), n / 2);
    EXPECT_NO_THROW(f.validate());
}

TEST_F(Pow2HashTableTest, ReuseRemovedSpace) {
    // Keys of varied sizes, replaced over and over, fit in the space of
    // removed keys, so the table does not keep growing.
    Pow2BlockFile f{path};
    HashTable t{f, HashTable::create(f, 1024)};
    for (int round = 0; round < 200; ++round) {
        for (int i = 0; i < 10; ++i)
            t.put(key(std::string(1 + (round * 7 + i) % 60, 'a' + i)), val(i));
        for (int i = 0; i < 10; ++i)
            ASSERT_TRUE(t.remove(key(std::string(1 + (round * 7 + i) % 60, 'a' + i))).has_value());
    }
    EXPECT_TRUE(t.empty());
    EXPECT_EQ(t.page_count(), 1u);
}

TEST_F(Pow2HashTableTest, LargeKeys) {
    // With 256 byte pages, keys over 16 bytes are stored in their own blocks.
    Pow2BlockFile f{path};
    auto root = HashTable::create(f, 256);
    f.set_root(root);
    {
        HashTable t{f, root};
        for (int i = 0; i < 300; ++i)
            t.put(key(std::string(i * 7 % 3000, 'k') + std::to_string(i)), val(i));
        EXPECT_EQ(t.size(), 300u);
        for (int i = 0; i < 300; ++i)
            ASSERT_EQ(t.get(key(std::string(i * 7 % 3000, 'k') + std::to_string(i))), val(i)) << i;
        EXPECT_EQ(t.put(key(std::string(2000, 'k') + "x"), val(1000)), std::nullopt);
        EXPECT_EQ(t.put(key(std::string(2000, 'k') + "x"), val(1001)), val(1000));
        EXPECT_EQ(t.remove(key(std::string(2000, 'k') + "x")), val(1001));
        EXPECT_EQ(keys_of(t).size(), 300u);
        t.destroy();
    }
    expect_all_free(f);
}

TEST_F(Pow2HashTableTest, KeyInFile) {
    // Keys that refer to the file's own data, across allocation.
    Pow2BlockFile f{path};
    HashTable t{f, HashTable::create(f, 256)};
    auto block = f.allocate(64);
    std::memcpy(block.data(), "file-key", 8);
    t.put({entry_type::string, {static_cast<const char*>(block.data()), 8}}, val(1));
    std::memset(block.data(), 'z', 64);
    t.put({entry_type::string, {static_cast<const char*>(block.data()), 64}}, val(2));
    EXPECT_EQ(t.get(key("file-key")), val(1));
    EXPECT_EQ(t.get(key(std::string(64, 'z'))), val(2));
}

TEST_F(Pow2HashTableTest, CollidingHashes) {
    // Keys with equal hashes cannot be split apart, so they go to overflow
    // pages, which are freed as they empty.
    constexpr int n = 500;
    Pow2BlockFile f{path};
    auto root = HashTable::create(f, 256);
    f.set_root(root);
    HashTable t{f, root, &constant_hash};
    for (int i = 0; i < n; ++i)
        ASSERT_FALSE(t.put(key(std::to_string(i)), val(i)).has_value());
    EXPECT_EQ(t.depth(), 0u);
    EXPECT_EQ(t.page_count(), 1u);
    EXPECT_EQ(keys_of(t).size(), (size_t)n);
    for (int i = 0; i < n; ++i)
        ASSERT_EQ(t.get(key(std::to_string(i))), val(i)) << i;

    for (int i = 0; i < n; i += 2)
        ASSERT_EQ(t.remove(key(std::to_string(i))), val(i));
    EXPECT_EQ(keys_of(t).size(), (size_t)n / 2);
    for (int i = 1; i < n; i += 2)
        ASSERT_EQ(t.remove(key(std::to_string(i))), val(i));
    EXPECT_TRUE(t.empty());
    // Only the root, the directory and the primary page remain.
    EXPECT_NO_THROW(f.validate());
    t.destroy();
    expect_all_free(f);
}

TEST_F(Pow2HashTableTest, DirectoryStaysProportionate) {
    // Separating these keys needs a directory of 2^41 entries, which is
    // refused in favor of overflow pages.
    constexpr int n = 2000;
    Pow2BlockFile f{path};
    HashTable t{f, HashTable::create(f, 256), &high_hash};
    for (int i = 0; i < n; ++i)
        ASSERT_FALSE(t.put(key(std::to_string(i)), val(i)).has_value());
    EXPECT_LE(t.depth(), 12u);
    EXPECT_EQ(keys_of(t).size(), (size_t)n);
    for (int i = 0; i < n; ++i)
        ASSERT_EQ(t.get(key(std::to_string(i))), val(i)) << i;
}

TEST_F(Pow2HashTableTest, SplitWithOverflow) {
    // A page that overflowed, because its keys share their low hash bits,
    // splits once a key with different bits arrives.
    Pow2BlockFile f{path};
    HashTable t{f, HashTable::create(f, 256), [] (const Entry& e) -> uint64_t {
        return e.data.starts_with("odd")? 1: 0;
    }};
    for (int i = 0; i < 100; ++i)
        t.put(key("even" + std::to_string(i)), val(i));
    EXPECT_EQ(t.depth(), 0u);
    for (int i = 0; i < 100; ++i)
        t.put(key("odd" + std::to_string(i)), val(100 + i));
    EXPECT_EQ(t.depth(), 1u);
    EXPECT_EQ(t.page_count(), 2u);
    EXPECT_EQ(keys_of(t).size(), 200u);
    for (int i = 0; i < 100; ++i) {
        ASSERT_EQ(t.get(key("even" + std::to_string(i))), val(i));
        ASSERT_EQ(t.get(key("odd" + std::to_string(i))), val(100 + i));
    }
    t.destroy();
    expect_all_free(f);
}

TEST_F(Pow2HashTableTest, Reopen) {
    {
        Pow2BlockFile f{path};
        auto root = HashTable::create(f, 512);
        f.set_root(root);
        HashTable t{f, root};
        for (int i = 0; i < 1000; ++i)
            t.put(key(std::to_string(i)), val(i));
        EXPECT_EQ(t.root(), root);
    }
    Pow2BlockFile f{path};
    EXPECT_NO_THROW(f.validate());
    HashTable t{f, f.root()};
    EXPECT_EQ(t.size(), 1000u);
    EXPECT_EQ(t.page_size(), 512u);
    for (int i = 0; i < 1000; ++i)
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
    auto root = HashTable::create(f, 256);
    f.set_root(root);
    HashTable t{f, root};
    for (int i = 0; i < 5000; ++i)
        t.put(key(std::string(i % 40, 'x') + std::to_string(i)), val(i));
    EXPECT_GT(t.depth(), 0u);
    t.destroy();
    EXPECT_TRUE(f.root().is_null());
    expect_all_free(f);
}
