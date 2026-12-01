/// @file
/// @b License: @n Apache License v2.0
/// @copyright Robert Dunnagan
#include <gtest/gtest.h>
#include <nodel/htable/fixed_block_file.hxx>

#include <cstring>
#include <filesystem>
#include <fstream>
#include <set>
#include <string>
#include <vector>

using namespace nodel::htable;

class FixedBlockFileTest : public ::testing::Test
{
  protected:
    void SetUp() override {
        auto info = ::testing::UnitTest::GetInstance()->current_test_info();
        path = std::filesystem::temp_directory_path() / (std::string{"nodel_test_fixed_blocks_"} + info->name());
        std::filesystem::remove(path);
    }

    void TearDown() override { std::filesystem::remove(path); }

    /// Returns the free list, from head to tail.
    static std::vector<FilePtr> free_list(const FixedBlockFile& f) {
        std::vector<FilePtr> list;
        for (auto b = f.free_head(); b != null_fptr; b = f.next_free(b))
            list.push_back(b);
        return list;
    }

    std::filesystem::path path;
};

TEST_F(FixedBlockFileTest, Create) {
    FixedBlockFile f{path};
    EXPECT_TRUE(f.is_open());
    EXPECT_EQ(f.block_size(), FixedBlockFile::default_block_size);
    EXPECT_EQ(f.first_offset(), 8192u);
    EXPECT_EQ(f.file_size(), 8192u);
    EXPECT_EQ(f.block_count(), 0u);
    EXPECT_EQ(f.free_head(), null_fptr);
    EXPECT_EQ(f.free_tail(), null_fptr);
    EXPECT_EQ(f.root(), null_fptr);
    EXPECT_NO_THROW(f.validate());
}

TEST_F(FixedBlockFileTest, SmallBlocks) {
    FixedBlockFile f{path, 32};
    EXPECT_EQ(f.block_size(), 32u);
    EXPECT_EQ(f.first_offset(), 96u);
    auto b = f.allocate();
    EXPECT_EQ(b, 96u);
    EXPECT_NO_THROW(f.validate());
}

TEST_F(FixedBlockFileTest, BlockSizeRecorded) {
    { FixedBlockFile f{path, 256}; }
    { FixedBlockFile f{path};      EXPECT_EQ(f.block_size(), 256u); }
    { FixedBlockFile f{path, 256}; EXPECT_EQ(f.block_size(), 256u); }
    FixedBlockFile f;
    EXPECT_THROW(f.open(path, 512), BlockFileError);
    EXPECT_FALSE(f.is_open());
}

TEST_F(FixedBlockFileTest, InvalidBlockSize) {
    FixedBlockFile f;
    EXPECT_THROW(f.open(path, 8), BlockFileError);
    EXPECT_THROW(f.open(path, 24), BlockFileError);
    EXPECT_THROW(f.open(path, 4097), BlockFileError);
    EXPECT_FALSE(f.is_open());
}

TEST_F(FixedBlockFileTest, NotABlockFile) {
    { std::ofstream os{path, std::ios::binary}; os << std::string(200, 'x'); }
    FixedBlockFile f;
    EXPECT_THROW(f.open(path), BlockFileError);
    EXPECT_FALSE(f.is_open());
}

TEST_F(FixedBlockFileTest, AllocateDistinctAligned) {
    FixedBlockFile f{path, 64};
    std::set<FilePtr> seen;
    for (int i = 0; i < 5000; ++i) {
        auto b = f.allocate();
        ASSERT_TRUE(seen.insert(b).second);
        ASSERT_GE(b, f.first_offset());
        ASSERT_EQ((b - f.first_offset()) % 64, 0u);
        ASSERT_LE(b + 64, f.file_size());
        ASSERT_EQ(reinterpret_cast<uintptr_t>(f.data(b)) % FixedBlockFile::alignment, 0u);
    }
    EXPECT_NO_THROW(f.validate());
}

TEST_F(FixedBlockFileTest, Growth) {
    FixedBlockFile f{path, 4096};
    f.allocate();
    EXPECT_EQ(f.block_count(), 16u);  // min_grow_size / 4096
    EXPECT_EQ(free_list(f).size(), 15u);
    for (int i = 0; i < 15; ++i) f.allocate();
    EXPECT_EQ(f.free_head(), null_fptr);
    EXPECT_EQ(f.free_tail(), null_fptr);
    f.allocate();
    EXPECT_EQ(f.block_count(), 16u + 17u);  // grows by the file size
    EXPECT_NO_THROW(f.validate());
}

TEST_F(FixedBlockFileTest, FreedBlocksGoToTail) {
    FixedBlockFile f{path, 4096};
    auto a = f.allocate();
    auto b = f.allocate();
    auto c = f.allocate();
    auto rest = free_list(f);
    ASSERT_EQ(rest.size(), 13u);

    f.deallocate(a);
    EXPECT_EQ(f.free_tail(), a);
    f.deallocate(c);
    f.deallocate(b);
    EXPECT_EQ(f.free_tail(), b);
    EXPECT_NO_THROW(f.validate());

    auto expected = rest;
    expected.insert(expected.end(), {a, c, b});
    EXPECT_EQ(free_list(f), expected);

    std::vector<FilePtr> drained;
    for (size_t i = 0; i < expected.size(); ++i) drained.push_back(f.allocate());
    EXPECT_EQ(drained, expected);
    EXPECT_EQ(f.free_head(), null_fptr);
}

TEST_F(FixedBlockFileTest, FreeIntoEmptyList) {
    FixedBlockFile f{path, 16384};
    std::vector<FilePtr> blocks;
    for (int i = 0; i < 4; ++i) blocks.push_back(f.allocate());
    ASSERT_EQ(f.free_head(), null_fptr);
    f.deallocate(blocks[2]);
    EXPECT_EQ(f.free_head(), blocks[2]);
    EXPECT_EQ(f.free_tail(), blocks[2]);
    EXPECT_EQ(f.next_free(blocks[2]), null_fptr);
    EXPECT_EQ(f.allocate(), blocks[2]);
    EXPECT_NO_THROW(f.validate());
}

TEST_F(FixedBlockFileTest, Persistence) {
    std::vector<FilePtr> blocks;
    std::vector<FilePtr> list;
    FilePtr root;
    {
        FixedBlockFile f{path, 128};
        for (int i = 0; i < 100; ++i) {
            auto b = f.allocate();
            std::memset(f.data(b), i, 128);
            blocks.push_back(b);
        }
        for (int i = 0; i < 100; i += 3) f.deallocate(blocks[i]);
        root = blocks[1];
        f.set_root(root);
        list = free_list(f);
        f.sync();
    }
    FixedBlockFile f{path};
    EXPECT_NO_THROW(f.validate());
    EXPECT_EQ(f.block_size(), 128u);
    EXPECT_EQ(f.root(), root);
    EXPECT_EQ(free_list(f), list);
    EXPECT_EQ(f.free_tail(), blocks[99]);
    for (int i = 1; i < 100; ++i) {
        if (i % 3 == 0) continue;
        auto p = static_cast<const unsigned char*>(f.data(blocks[i]));
        for (int j = 0; j < 128; ++j) ASSERT_EQ(p[j], (unsigned char)i) << "block " << i;
    }
}

TEST_F(FixedBlockFileTest, InvalidPointers) {
    FixedBlockFile f{path};
    auto b = f.allocate();
    EXPECT_THROW(f.deallocate(null_fptr), BlockFileError);
    EXPECT_THROW(f.deallocate(b + 16), BlockFileError);
    EXPECT_THROW(f.deallocate(f.file_size()), BlockFileError);
    EXPECT_THROW(f.deallocate(f.file_size() - 16), BlockFileError);
    EXPECT_THROW(f.data(b + 1), BlockFileError);
    EXPECT_THROW(f.set_root(1), BlockFileError);
    EXPECT_NO_THROW(f.validate());
}

TEST_F(FixedBlockFileTest, DoubleFreeOfHeadOrTail) {
    FixedBlockFile f{path};
    auto a = f.allocate();
    f.deallocate(a);
    EXPECT_THROW(f.deallocate(a), BlockFileError);             // tail
    EXPECT_THROW(f.deallocate(f.free_head()), BlockFileError); // head
    EXPECT_NO_THROW(f.validate());
}

TEST_F(FixedBlockFileTest, DeallocateRoot) {
    FixedBlockFile f{path};
    auto a = f.allocate();
    f.set_root(a);
    EXPECT_EQ(f.root(), a);
    f.deallocate(a);
    EXPECT_EQ(f.root(), null_fptr);
}

TEST_F(FixedBlockFileTest, ValidateDetectsCycle) {
    FixedBlockFile f{path};
    f.allocate();
    auto head = f.free_head();
    ASSERT_NE(head, f.free_tail());
    FilePtr self = head;
    std::memcpy(f.data(head), &self, sizeof(self));
    EXPECT_THROW(f.validate(), BlockFileError);
}

TEST_F(FixedBlockFileTest, OpenDetectsBadTail) {
    FilePtr tail;
    {
        FixedBlockFile f{path};
        f.allocate();
        tail = f.free_tail();
        FilePtr next = f.free_head();
        std::memcpy(f.data(tail), &next, sizeof(next));
    }
    FixedBlockFile f;
    EXPECT_THROW(f.open(path), BlockFileError);
}

TEST_F(FixedBlockFileTest, Move) {
    FixedBlockFile f{path};
    auto a = f.allocate();
    FixedBlockFile g{std::move(f)};
    EXPECT_FALSE(f.is_open());
    EXPECT_TRUE(g.is_open());
    g.deallocate(a);
    EXPECT_EQ(g.free_tail(), a);
    EXPECT_NO_THROW(g.validate());
}
