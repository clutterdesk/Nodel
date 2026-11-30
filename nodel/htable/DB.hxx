/// @b License: @n Apache License v2.0
/// @copyright Robert Dunnagan
#pragma once

#include <nodel/core/Object.hxx>
#include <nodel/filesystem/Directory.hxx>
#include <nodel/htable/hashtable.hxx>

#include <filesystem>
#include <memory>
#include <string>
#include <unordered_map>

namespace nodel::htable {

/// The typed view of the hash table used by @ref DB.
template <size_t SizeBytes = 8>
using BasicObjectMap = HashMap<Key, Object, BlockFile<SizeBytes>>;

using ObjectMap = BasicObjectMap<>;

/////////////////////////////////////////////////////////////////////////////
/// Shares one open BlockFile per path among the @ref DB instances that use it.
/// - Two BlockFiles mapping the same file would each cache the file size and
///   mapping, and growth through one would corrupt the other, so every DB on
///   a path must use the same BlockFile.
/// - A file that does not exist, or is empty, is created holding an empty
///   hash table, atomically.  An existing file with no root block is given an
///   empty hash table as its root, in place.
/// - The class is not synchronized.
/// @tparam SizeBytes The block size width of the files (see @ref BlockFile).
///   Each width has its own instance, and a file can only be opened with
///   the width it was created with.
/////////////////////////////////////////////////////////////////////////////
template <size_t SizeBytes = 8>
class FileManager
{
  public:
    using File = BlockFile<SizeBytes>;
    using Map  = BasicObjectMap<SizeBytes>;

    struct Entry
    {
        explicit Entry(const std::filesystem::path& path)
          : path{create(path)}, file{path}, map{file, root_of(file)} {}

        /// Modifies the file atomically, using a swap file.
        /// - The file is copied to the swap file, which is cloned rather than
        ///   copied where the filesystem supports it.  @p func is called with
        ///   a map of the copy, which is then renamed over the file, and the
        ///   file is reopened.
        /// - If the process exits during the update, the file is either
        ///   unchanged or fully updated, though a swap file may be left
        ///   behind.
        /// - If the operating system crashes, or power is lost, the file is
        ///   either unchanged or fully updated only if @p sync is true, in
        ///   which case the swap file is flushed to storage before it is
        ///   renamed, and the rename is flushed before returning.  If @p sync
        ///   is false, the rename may reach storage before the modified
        ///   pages, and the file may be corrupted.
        /// - The file is closed during the update, since Windows cannot copy
        ///   or replace a file that is open, so the update invalidates every
        ///   iterator of @ref map.
        /// - If an exception is thrown, the file is unchanged.
        template <class Func>
        void update(Func&& func, bool sync);

        std::filesystem::path path;
        File   file;
        Map    map;
        size_t ref_count = 1;

      private:
        static std::filesystem::path swap_path_of(const std::filesystem::path& path) {
            auto swap = path;
            swap += ".swap";
            return swap;
        }

        /// Creates the file at @p path holding an empty hash table, if it
        /// does not exist or is empty.
        /// @return @p path.
        static const std::filesystem::path& create(const std::filesystem::path& path);

        /// Returns the root block of @p file, creating an empty table if
        /// the file has none.
        static FilePtr root_of(File& file) {
            if (file.root() == null_fptr)
                file.set_root(Map::create(file));
            return file.root();
        }

        void reopen() {
            file.open(path);
            map = Map{file, root_of(file)};
        }
    };

    static FileManager& get_instance() {
        static FileManager instance;
        return instance;
    }

    /// Opens, or creates, the file at @p path, and returns its shared entry.
    /// @throw BlockFileError if the file is not a valid hash table file, or
    ///   has a different block size width.
    Entry* open(const std::filesystem::path& path);

    /// Releases an entry returned by @ref open, closing the file when it is
    /// no longer used.
    void close(Entry* p_entry);

  private:
    static std::string key_of(const std::filesystem::path& path) {
        return std::filesystem::weakly_canonical(path).string();
    }

    std::unordered_map<std::string, std::unique_ptr<Entry>> m_entries;
};

template <size_t SizeBytes>
const std::filesystem::path& FileManager<SizeBytes>::Entry::create(const std::filesystem::path& path) {
    std::error_code ec;
    if (std::filesystem::exists(path, ec) && std::filesystem::file_size(path, ec) > 0)
        return path;
    if (ec)
        throw BlockFileError("stat failed: " + ec.message() + " (" + path.string() + ")");

    auto swap = swap_path_of(path);
    std::filesystem::remove(swap, ec);
    try {
        {
            File file{swap};
            file.set_root(Map::create(file));
            file.sync();
        }
        std::filesystem::rename(swap, path);
        sync_directory(path.parent_path());
    } catch (...) {
        std::filesystem::remove(swap, ec);
        throw;
    }
    return path;
}

template <size_t SizeBytes>
template <class Func>
void FileManager<SizeBytes>::Entry::update(Func&& func, bool sync) {
    auto swap = swap_path_of(path);
    std::error_code ec;
    std::filesystem::remove(swap, ec);

    file.close();
    try {
        clone_file(path, swap);
        {
            File swap_file{swap};
            if (swap_file.root() == null_fptr)
                throw BlockFileError("hash table file has no root (" + path.string() + ")");
            Map swap_map{swap_file, swap_file.root()};
            func(swap_map);
            if (sync) swap_file.sync();
        }
        std::filesystem::rename(swap, path);
    } catch (...) {
        std::filesystem::remove(swap, ec);
        reopen();
        throw;
    }

    reopen();
    if (sync) sync_directory(path.parent_path());
}

template <size_t SizeBytes>
typename FileManager<SizeBytes>::Entry* FileManager<SizeBytes>::open(const std::filesystem::path& path) {
    auto key = key_of(path);
    if (auto it = m_entries.find(key); it != m_entries.end()) {
        ++it->second->ref_count;
        return it->second.get();
    }
    auto p_entry = std::make_unique<Entry>(path);
    auto p_raw = p_entry.get();
    m_entries.emplace(std::move(key), std::move(p_entry));
    return p_raw;
}

template <size_t SizeBytes>
void FileManager<SizeBytes>::close(Entry* p_entry) {
    if (--p_entry->ref_count > 0)
        return;
    for (auto it = m_entries.begin(); it != m_entries.end(); ++it) {
        if (it->second.get() == p_entry) {
            m_entries.erase(it);
            return;
        }
    }
}

/////////////////////////////////////////////////////////////////////////////
/// A simple key/value store backed by an on-disk @ref HashTable.
/// - This is the hash table counterpart of nodel::kvdb::DB, and has the same
///   interface and semantics, except as noted here.
/// - Multiple objects may operate on the same file, which they share through
///   @ref FileManager, but no synchronization is provided.  Use
///   Object::refresh or Object::reset to synchronize one object after changes
///   have been made to the file.
/// - Updates and deletes are applied atomically when Object::save is called,
///   by applying them to a copy of the file, which then replaces it (see
///   FileManager::Entry::update).  Where the filesystem cannot clone the file
///   (APFS, Btrfs and XFS can), each save copies the whole file.
/// - A save is atomic across a process crash.  It is atomic across an
///   operating system crash or power loss only if it is durable, which is
///   requested with @ref set_sync, or the @c sync option of Object::save.
/// - Iteration is in hash bucket order, not key order, and iteration over a
///   Slice scans the whole table.
/// - Keys use the canonical Key encoding (see codec.hxx), so keys that
///   compare equal are the same key: true, 1 and 1.0 are one key, and a bool
///   key is read back as an Int.
/// @tparam SizeBytes The block size width of the file: 2, 4 or 8 (see
///   @ref BlockFile and @ref HashTable for the limits of the narrower
///   widths).  Opening a file created with a different width reports a
///   read error.
/////////////////////////////////////////////////////////////////////////////
template <size_t SizeBytes = 8>
class DB : public nodel::DataSource
{
  public:
    using Manager = FileManager<SizeBytes>;
    using Map     = BasicObjectMap<SizeBytes>;

    DB(const std::filesystem::path& path, Origin origin);
    DB(DataSource::Origin origin) : DB({}, origin) {}
    ~DB();

    DB(const DB&) = delete;
    DB(DB&&) = delete;
    DB* operator = (const DB&) = delete;
    DB* operator = (DB&&) = delete;

    /// If true, Object::save waits for the updated file, and its directory
    /// entry, to reach storage before returning, so the save is durable as
    /// well as atomic.
    /// - A single save can also be made durable by passing the option
    ///   @c sync=true to Object::save.
    void set_sync(bool sync) { m_sync = sync; }

    DataSource* new_instance(const Object& target, Origin origin) const override {
        auto p_ds = new DB(std::filesystem::path{}, origin);
        p_ds->m_sync = m_sync;
        return p_ds;
    }

    void configure(const Object& uri) override;

    void read_type(const Object& target) override { ASSERT(false); }
    void read(const Object& target) override;
    void write(const Object&, const Object& cache, const Object& options) override;

    Object read_key(const Object&, const Key& k) override;
    void write_key(const Object&, const Key& k, const Object& v) override;
    void commit(const Object& target, const Object& data, const KeyList& del_keys, const Object& options) override;

    /// Iterates the pairs of the table whose keys are in a Slice.
    /// - Advancing decodes the next matching pair, which @ref load copies
    ///   out of the mapped file.
    class Cursor
    {
      public:
        Cursor(DB* p_db, const Slice& slice);
        bool advance(bool first);
        virtual ~Cursor() = default;

      protected:
        virtual void load(Key&& key, const Object& value) = 0;

      private:
        DB* mp_ds;
        typename Map::Iterator m_it;
        typename Map::Iterator m_end;
        Slice m_slice;
    };

    class KeyIterator : public nodel::DataSource::KeyIterator, private Cursor
    {
      public:
        KeyIterator(DB* p_db, const Slice& slice) : Cursor{p_db, slice} { if (!this->advance(true)) m_key = nil; }
        bool next_impl() override { return this->advance(false); }
      private:
        void load(Key&& key, const Object&) override { m_key = std::move(key); }
    };

    class ValueIterator : public nodel::DataSource::ValueIterator, private Cursor
    {
      public:
        ValueIterator(DB* p_db, const Slice& slice) : Cursor{p_db, slice} { if (!this->advance(true)) m_value.release(); }
        bool next_impl() override { return this->advance(false); }
      private:
        void load(Key&&, const Object& value) override { m_value = value; }
    };

    class ItemIterator : public nodel::DataSource::ItemIterator, private Cursor
    {
      public:
        ItemIterator(DB* p_db, const Slice& slice) : Cursor{p_db, slice} { if (!this->advance(true)) m_item.first = nil; }
        bool next_impl() override { return this->advance(false); }
      private:
        void load(Key&& key, const Object& value) override { m_item.first = std::move(key); m_item.second = value; }
    };

    std::unique_ptr<nodel::DataSource::KeyIterator> key_iter() override     { return key_iter(Slice{}); }
    std::unique_ptr<nodel::DataSource::ValueIterator> value_iter() override { return value_iter(Slice{}); }
    std::unique_ptr<nodel::DataSource::ItemIterator> item_iter() override   { return item_iter(Slice{}); }

    std::unique_ptr<nodel::DataSource::KeyIterator> key_iter(const Slice&) override;
    std::unique_ptr<nodel::DataSource::ValueIterator> value_iter(const Slice&) override;
    std::unique_ptr<nodel::DataSource::ItemIterator> item_iter(const Slice&) override;

  private:
    bool open(const Object& target);
    Map& map() { return mp_entry->map; }

  private:
    std::filesystem::path m_path;
    typename Manager::Entry* mp_entry = nullptr;
    ItemList m_updates;
    bool m_update_all = false;
    bool m_sync = false;
};


template <size_t SizeBytes>
DB<SizeBytes>::DB(const std::filesystem::path& path, Origin origin)
  : nodel::DataSource(Kind::SPARSE, Object::OMAP, origin)
  , m_path{path} {
    if (!path.empty()) open(nil);
}

template <size_t SizeBytes>
DB<SizeBytes>::~DB() {
    if (mp_entry != nullptr) {
        Manager::get_instance().close(mp_entry);
        mp_entry = nullptr;
    }
}

/// Opens the file, if it is not already open.
/// @return False if the file could not be opened, and the error was reported
/// without throwing.
template <size_t SizeBytes>
bool DB<SizeBytes>::open(const Object& target) {
    if (mp_entry != nullptr) return true;
    auto path = m_path.empty()? nodel::filesystem::path(target): m_path;
    if (path.empty()) {
        report_read_error("hash table DataSource has no path");
        return false;
    }
    try {
        mp_entry = Manager::get_instance().open(path);
    } catch (const std::exception& e) {
        report_read_error(e.what());
        return false;
    }
    return true;
}

template <size_t SizeBytes>
DB<SizeBytes>::Cursor::Cursor(DB* p_ds, const Slice& slice) : mp_ds{p_ds}, m_slice{slice} {
    if (mp_ds->open(nil)) {
        m_it = mp_ds->map().begin();
        m_end = mp_ds->map().end();
    }
}

template <size_t SizeBytes>
bool DB<SizeBytes>::Cursor::advance(bool first) {
    try {
        if (!first && m_it != m_end) ++m_it;
        for (; m_it != m_end; ++m_it) {
            auto [key, value] = *m_it;
            if (m_slice.is_empty() || m_slice.contains(key)) {
                load(std::move(key), value);
                return true;
            }
        }
    } catch (const std::exception& e) {
        m_it = m_end;
        mp_ds->report_read_error(e.what());
    }
    return false;
}

template <size_t SizeBytes>
std::unique_ptr<nodel::DataSource::KeyIterator> DB<SizeBytes>::key_iter(const Slice& slice) {
    return std::make_unique<KeyIterator>(this, slice);
}

template <size_t SizeBytes>
std::unique_ptr<nodel::DataSource::ValueIterator> DB<SizeBytes>::value_iter(const Slice& slice) {
    return std::make_unique<ValueIterator>(this, slice);
}

template <size_t SizeBytes>
std::unique_ptr<nodel::DataSource::ItemIterator> DB<SizeBytes>::item_iter(const Slice& slice) {
    return std::make_unique<ItemIterator>(this, slice);
}

template <size_t SizeBytes>
void DB<SizeBytes>::configure(const Object& uri) {
    DataSource::configure(uri);

    auto path = uri.get("path"_key);
    if (path == nil || path.size() == 0)
        path = uri.get("query.path"_path);
    m_path = path.to_str();
}

template <size_t SizeBytes>
void DB<SizeBytes>::read(const Object& target) {
    if (!open(target)) return;
    try {
        for (auto [key, value] : map())
            read_set(target, key, value);
    } catch (const std::exception& e) {
        report_read_error(e.what());
    }
}

template <size_t SizeBytes>
void DB<SizeBytes>::write(const Object& target, const Object& data, const Object& options) {
    m_update_all = true;
}

template <size_t SizeBytes>
Object DB<SizeBytes>::read_key(const Object& target, const Key& key) {
    if (!open(target)) return nil;
    try {
        if (auto value = map().get(key))
            return *value;
    } catch (const std::exception& e) {
        report_read_error(e.what());
    }
    return nil;
}

template <size_t SizeBytes>
void DB<SizeBytes>::write_key(const Object& target, const Key& key, const Object& value) {
    m_updates.push_back(std::make_pair(key, value));
}

template <size_t SizeBytes>
void DB<SizeBytes>::commit(const Object& target, const Object& data, const KeyList& del_keys, const Object& options) {
    if (!open(target)) return;

    bool update_all = m_update_all;
    auto updates = std::move(m_updates);
    m_updates.clear();
    m_update_all = false;
    if (del_keys.empty() && !update_all && updates.empty())
        return;

    try {
        bool sync = m_sync || options.get_if("sync"_key, Object{false}).cast<bool>();
        mp_entry->update([&] (Map& m) {
            for (const auto& key : del_keys)
                m.remove(key);

            if (update_all) {
                for (auto& item : data.iter_items())
                    m.put(item.first, item.second);
            } else {
                for (auto& item : updates)
                    m.put(item.first, item.second);
            }
        }, sync);
    } catch (const std::exception& e) {
        report_write_error(e.what());
    }
}

} // namespace nodel::htable
