/// @b License: @n Apache License v2.0
/// @copyright Robert Dunnagan
#pragma once

#include <nodel/core/Object.hxx>
#include <nodel/filesystem/Directory.hxx>
#include <nodel/htbl/HashMap.hxx>

#include <filesystem>
#include <memory>
#include <string>
#include <unordered_map>

namespace nodel::htbl {

/// The typed view of the hash table used by @ref DB.
using ObjectMap = HashMap<Key, Object>;

/// The page size, in bytes, of the hash table of a new DB file, unless
/// configured.
constexpr uint64_t default_page_size = HashTable::default_page_size;

/////////////////////////////////////////////////////////////////////////////
/// Shares one open Pow2BlockFile per path among the @ref DB instances that
/// use it.
/// - Two Pow2BlockFiles mapping the same file would each cache the file size and
///   mapping, and growth through one would corrupt the other, so every DB on
///   a path must use the same Pow2BlockFile.
/// - A file that does not exist, is empty, or has no root block is given an
///   empty hash table, atomically (see @ref Entry::swap_save).
/// - The file is never modified in place.  Every modification is made to a
///   copy, which then replaces it, so a crash cannot corrupt it.
/// - The page size of a created table is fixed when it is created.  An
///   existing table keeps its own.
/// - The class is not synchronized.
/////////////////////////////////////////////////////////////////////////////
class FileManager
{
  public:
    using File = Pow2BlockFile;
    using Map  = ObjectMap;

    struct Entry
    {
        Entry(const std::filesystem::path& path, uint64_t page_size, double auto_defrag_ratio)
          : path{create(path, page_size, auto_defrag_ratio)}, file{path}, map{file, root_of(file)} {}

        /// Modifies the file atomically, using a swap file (see
        /// @ref Pow2BlockFile::swap_save).
        /// - @p func is called with a map of a copy of the file, which then
        ///   replaces the file, and the file is reopened.
        /// - The file is either unchanged or fully updated after a process
        ///   crash, an operating system crash, or a power loss, whether or
        ///   not @p sync is true.  If @p sync is true, the update is also
        ///   durable: it has reached storage when this returns.
        /// - The file is closed during the update, since Windows cannot copy
        ///   or replace a file that is open, so the update invalidates every
        ///   iterator of @ref map.
        /// - If an exception is thrown, the file is unchanged, unless it was
        ///   thrown while making the replaced file durable.
        template <class Func>
        void update(Func&& func, bool sync);

        std::filesystem::path path;
        File     file;
        Map      map;
        size_t   ref_count = 1;

      private:
        /// Creates the file at @p path holding an empty hash table with
        /// pages of @p page_size bytes, if it does not exist, is empty, or
        /// has no root block.
        /// - An existing table is defragmented (see
        ///   Pow2BlockFile::defragment) if @p auto_defrag_ratio is greater
        ///   than 0, its fragmentation is greater than
        ///   @p auto_defrag_ratio, and it has been modified since it was
        ///   last defragmented (see Pow2BlockFile::is_defragmented).
        /// @return @p path.
        static const std::filesystem::path& create(const std::filesystem::path& path, uint64_t page_size,
                                                   double auto_defrag_ratio);

        static Pow2Addr root_of(File& file) {
            if (file.root().is_null())
                throw BlockFileError("hash table file has no root");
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
    /// - A new table has pages of @p page_size bytes.  This is ignored if
    ///   the file is already open, or holds a table.
    /// - If @p auto_defrag_ratio is greater than 0, and the file is not
    ///   already open, the file is defragmented before it is opened if its
    ///   fragmentation (see Pow2BlockFile::fragmentation) is greater than
    ///   @p auto_defrag_ratio, unless it has not been modified since it was
    ///   last defragmented (see Pow2BlockFile::is_defragmented), as that
    ///   would reclaim nothing.  A file that is already open is not
    ///   defragmented, as it is shared.
    /// @throw BlockFileError if the file is not a valid hash table file, or
    ///   cannot be defragmented.
    Entry* open(const std::filesystem::path& path, uint64_t page_size = default_page_size,
                double auto_defrag_ratio = 0.0);

    /// Releases an entry returned by @ref open, closing the file when it is
    /// no longer used.
    void close(Entry* p_entry);

  private:
    static std::string key_of(const std::filesystem::path& path) {
        return std::filesystem::weakly_canonical(path).string();
    }

    std::unordered_map<std::string, std::unique_ptr<Entry>> m_entries;
};

inline
const std::filesystem::path& FileManager::Entry::create(const std::filesystem::path& path, uint64_t page_size,
                                                       double auto_defrag_ratio) {
    std::error_code ec;
    bool exists = std::filesystem::exists(path, ec) && std::filesystem::file_size(path, ec) > 0;
    if (ec)
        throw BlockFileError("stat failed: " + ec.message() + " (" + path.string() + ")");

    if (exists) {
        bool defrag;
        {
            File file{path};
            if (file.root().is_null())
                defrag = false;
            else if (auto_defrag_ratio > 0.0 && !file.is_defragmented() &&
                     file.fragmentation() > auto_defrag_ratio)
                defrag = true;
            else
                return path;
        }
        if (defrag) {
            File{}.defragment(path);
            return path;
        }
    }

    File::swap_save(path, exists, true, [page_size] (File& file) {
        file.set_root(Map::create(file, page_size));
    });
    return path;
}

template <class Func>
void FileManager::Entry::update(Func&& func, bool sync) {
    file.close();
    try {
        File::swap_save(path, true, sync, [&] (File& swap_file) {
            if (swap_file.root().is_null())
                throw BlockFileError("hash table file has no root (" + path.string() + ")");
            Map swap_map{swap_file, swap_file.root()};
            func(swap_map);
        });
    } catch (...) {
        reopen();
        throw;
    }
    reopen();
}

inline
FileManager::Entry* FileManager::open(const std::filesystem::path& path, uint64_t page_size,
                                      double auto_defrag_ratio) {
    auto key = key_of(path);
    if (auto it = m_entries.find(key); it != m_entries.end()) {
        ++it->second->ref_count;
        return it->second.get();
    }
    auto p_entry = std::make_unique<Entry>(path, page_size, auto_defrag_ratio);
    auto p_raw = p_entry.get();
    m_entries.emplace(std::move(key), std::move(p_entry));
    return p_raw;
}

inline
void FileManager::close(Entry* p_entry) {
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
/// - A save is atomic across a process crash, an operating system crash
///   and a power loss.  It is also durable if requested with @ref set_sync,
///   or the @c sync option of Object::save; otherwise a crash shortly after
///   a save may lose it, leaving the file as it was before.
/// - Iteration is in hash table page order, not key order, and iteration over a
///   Slice scans the whole table.
/// - Keys use the canonical Key encoding (see codec.hxx), so keys that
///   compare equal are the same key: true, 1 and 1.0 are one key, and a bool
///   key is read back as an Int.
/// - The hash table grows as keys are added.  A new file is created with
///   the page size set with @ref set_page_size.  An existing file keeps
///   its own.
/// - Updates leave free blocks in the file, which may be reclaimed by
///   defragmenting it when it is opened (see @ref set_auto_defrag_ratio).
/////////////////////////////////////////////////////////////////////////////
class DB : public nodel::DataSource
{
  public:
    using Manager = FileManager;
    using Map     = ObjectMap;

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

    /// The page size, in bytes, of the table, if the file is created by
    /// this DB.  It must be set before the file is opened.
    void set_page_size(uint64_t page_size) { m_page_size = page_size; }

    /// If greater than 0, the file is defragmented just before it is opened
    /// if its fragmentation is greater than @p ratio, and it has been
    /// modified since it was last defragmented (see FileManager::open).  It must be set before the file is opened, and
    /// has no effect if another DB already has the file open.
    /// - Fragmentation is the fraction of the file in free blocks, from 0
    ///   to 1 (see Pow2BlockFile::fragmentation).
    void set_auto_defrag_ratio(double ratio) { m_auto_defrag_ratio = ratio; }

    DataSource* new_instance(const Object& target, Origin origin) const override {
        auto p_ds = new DB(std::filesystem::path{}, origin);
        p_ds->m_sync = m_sync;
        p_ds->m_page_size = m_page_size;
        p_ds->m_auto_defrag_ratio = m_auto_defrag_ratio;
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
        Map::Iterator m_it;
        Map::Iterator m_end;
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
    bool open(const std::filesystem::path& path);
    Map& map() { return mp_entry->map; }

  private:
    std::filesystem::path m_path;
    Manager::Entry* mp_entry = nullptr;
    ItemList m_updates;
    bool m_update_all = false;
    bool m_sync = false;
    uint64_t m_page_size = default_page_size;
    double m_auto_defrag_ratio = 0.0;
};


/// The file is opened when it is first used, so that the DB may be configured first.
inline
DB::DB(const std::filesystem::path& path, Origin origin)
  : nodel::DataSource(Kind::SPARSE, Object::OMAP, origin)
  , m_path{path} {}

inline
DB::~DB() {
    if (mp_entry != nullptr) {
        Manager::get_instance().close(mp_entry);
        mp_entry = nullptr;
    }
}

/// Opens the file, if it is not already open.
/// @return False if the file could not be opened, and the error was reported
/// without throwing.
inline
bool DB::open(const std::filesystem::path& path) {
    if (mp_entry != nullptr) return true;
    if (path.empty()) {
        report_read_error("hash table DataSource has no path");
        return false;
    }
    try {
        mp_entry = Manager::get_instance().open(path, m_page_size, m_auto_defrag_ratio);
    } catch (const std::exception& e) {
        report_read_error(e.what());
        return false;
    }
    return true;
}

inline
DB::Cursor::Cursor(DB* p_ds, const Slice& slice) : mp_ds{p_ds}, m_slice{slice} {
    if (mp_ds->open(mp_ds->m_path)) {
        m_it = mp_ds->map().begin();
        m_end = mp_ds->map().end();
    }
}

inline
bool DB::Cursor::advance(bool first) {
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

inline
std::unique_ptr<nodel::DataSource::KeyIterator> DB::key_iter(const Slice& slice) {
    return std::make_unique<KeyIterator>(this, slice);
}

inline
std::unique_ptr<nodel::DataSource::ValueIterator> DB::value_iter(const Slice& slice) {
    return std::make_unique<ValueIterator>(this, slice);
}

inline
std::unique_ptr<nodel::DataSource::ItemIterator> DB::item_iter(const Slice& slice) {
    return std::make_unique<ItemIterator>(this, slice);
}

inline
void DB::configure(const Object& uri) {
    DataSource::configure(uri);

    auto path = uri.get("path"_key);
    if (path == nil || path.size() == 0)
        path = uri.get("query.path"_path);
    m_path = path.to_str();
}

inline
void DB::read(const Object& target) {
    if (!open(m_path.empty()? nodel::filesystem::path(target): m_path)) return;
    try {
        for (auto [key, value] : map())
            read_set(target, key, value);
    } catch (const std::exception& e) {
        report_read_error(e.what());
    }
}

inline
void DB::write(const Object& target, const Object& data, const Object& options) {
    m_update_all = true;
}

inline
Object DB::read_key(const Object& target, const Key& key) {
    if (!open(m_path.empty()? nodel::filesystem::path(target): m_path)) return nil;
    try {
        if (auto value = map().get(key))
            return *value;
    } catch (const std::exception& e) {
        report_read_error(e.what());
    }
    return nil;
}

inline
void DB::write_key(const Object& target, const Key& key, const Object& value) {
    m_updates.push_back(std::make_pair(key, value));
}

inline
void DB::commit(const Object& target, const Object& data, const KeyList& del_keys, const Object& options) {
    if (!open(m_path.empty()? nodel::filesystem::path(target): m_path)) return;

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

} // namespace nodel::htbl
