/// @b License: @n Apache License v2.0
/// @copyright Robert Dunnagan
#pragma once

#include <nodel/core/Object.hxx>
#include <nodel/filesystem/Directory.hxx>
#include <nodel/support/Finally.hxx>
#include <nodel/zip.hxx>

#include <limits>
#include <memory>
#include <queue>
#include <sstream>
#include <system_error>

namespace nodel {
namespace filesystem {

class ZipFile : public File
{
  public:
    ZipFile(Origin origin) : File(Kind::COMPLETE, Object::OMAP, origin, Multilevel::YES) { set_mode(mode() | Mode::INHERIT); }
    ZipFile()              : ZipFile(Origin::MEMORY) {}

    DataSource* new_instance(const Object& target, Origin origin) const override { return new ZipFile(origin); }

    void read(const Object& target) override;
    void write(const Object& target, const Object& cache, const Object&) override;

  protected:
    void free_resources() override;

  private:
    std::shared_ptr<zip::ZipFileReader> mp_reader;
};


namespace impl {

class ZipFileEntry : public File
{
  public:
    ZipFileEntry(const std::shared_ptr<zip::ZipFileReader>& p_reader, size_t index, Origin origin)
    : File(Kind::COMPLETE, origin, Multilevel::NO), mp_reader{p_reader}, m_index{index}
    { set_mode(mode() | Mode::INHERIT); }

    ZipFileEntry(const std::shared_ptr<zip::ZipFileReader>& p_reader, size_t index)
    : ZipFileEntry(p_reader, index, DataSource::Origin::SOURCE) {}

    DataSource* new_instance(const Object& target, Origin origin) const override {
        return new ZipFileEntry(mp_reader, m_index, origin);
    }

    void read(const Object& target) override;
    void write(const Object& target, const Object& cache, const Object&) override {}

  private:
    std::shared_ptr<zip::ZipFileReader> mp_reader;  ///< null for an entry not yet saved
    size_t m_index;

  friend class nodel::filesystem::ZipFile;
};

}  // namespace impl


inline
void ZipFile::read(const Object& target) {
    ASSERT(!mp_reader);

    auto fpath = require_path(target);
    auto r_reg = get_registry(target);
    auto r_fs = get_fs(target);

    try {
        mp_reader = std::make_shared<zip::ZipFileReader>(r_fs->open_read(fpath));
    } catch (std::exception& exc) {
        throw NodelException(fs_error_message(r_fs, fpath, exc));
    }

    OrderedMap zip_map;
    const auto& entries = mp_reader->entries();
    for (size_t i=0; i<entries.size(); ++i)
    {
        const auto& entry = entries[i];
        if (!entry.is_directory()) {
            std::filesystem::path fpath{entry.name};
            auto r_ser = r_reg->get_serializer(fpath);
            if (r_ser && !entry.is_encrypted()) {
                auto p_ds = new impl::ZipFileEntry(mp_reader, i);
                p_ds->set_options(options());

                KeyList keys;
                Key first_key;
                size_t k = 0;
                for (const auto& felem : fpath) {
                    if (k++ == 0) first_key = felem.string(); else keys.push_back(felem.string());
                }

                if (k > 0) {
                    if (k == 1) {
                        zip_map[first_key] = p_ds;
                    } else if (k == 2) {
                        Object& child = zip_map[first_key];
                        if (child.is_empty()) child.set(Object::OMAP);
                        zip_map[first_key].set(keys[0], p_ds);
                    } else {
                        Object& child = zip_map[first_key];
                        if (child.is_empty()) child.set(Object::OMAP);
                        zip_map[first_key].set(OPath{keys}, p_ds);
                    }
                }
            }
        }
    }

    for (auto& item : zip_map) {
        read_set(target, item.first, item.second);
    }
}

inline
void ZipFile::write(const Object& target, const Object& cache, const Object& save_options) {
    auto fpath = require_path(target);
    auto r_reg = get_registry(target);
    auto r_fs = get_fs(target);

    // The archive is written to a temporary file, which replaces the original
    // once it's complete.  Entries not yet loaded are read from the original
    // archive while writing.
    auto tmp_fpath = fpath;
    tmp_fpath += ".tmp";

    bool committed = false;
    Finally finally{ [&committed, &tmp_fpath, &r_fs] () {
        if (!committed) {
            try { r_fs->remove(tmp_fpath); } catch (...) {}
        }
    }};

    // written file entries, and their names in the archive
    std::vector<std::pair<Object, std::string>> written;

    try {
        auto p_out = r_fs->open_write(tmp_fpath, true);
        zip::ZipFileWriter writer{*p_out};

        // prime queue
        std::queue<std::pair<OPath, Object>> fifo;
        for (auto& child: target.iter_values())
            fifo.push(std::make_pair(child.path(target), child));

        // save entries
        while (!fifo.empty()) {
            auto item = fifo.front();
            auto& rel_path = item.first;
            auto obj = item.second;
            fifo.pop();

            std::filesystem::path rel_fpath;
            for (const auto& key : rel_path)
                rel_fpath /= key.to_str();

            auto item_fpath = fpath / rel_fpath;
            auto name = rel_fpath.generic_string();

            auto p_ds = obj.data_source<impl::ZipFileEntry>();
            if (p_ds == nullptr && looks_like_directory(r_reg, item_fpath, obj)) {
                writer.add_directory(name);
                for (auto& item: obj.iter_items())
                    fifo.push(std::make_pair(OPath{rel_path, item.first}, item.second));
            } else if (r_reg->has_association(item_fpath)) {
                auto r_serial = r_reg->get_serializer(item_fpath);
                std::stringstream stream;
                r_serial->write(stream, obj, save_options);
                writer.add(name, stream.view());

                if (p_ds == nullptr) {
                    p_ds = new impl::ZipFileEntry(nullptr, 0, Origin::MEMORY);
                    p_ds->set_options(options());
                    p_ds->bind(obj);
                }
                written.emplace_back(obj, name);  // holds the data source
            }
        }

        writer.close();
        p_out->close();
    } catch (std::exception& exc) {
        report_write_error(r_fs->describe(tmp_fpath), exception_message(exc));
        return;
    }

    // replace the original archive
    if (mp_reader) mp_reader->close();
    try {
        r_fs->rename(tmp_fpath, fpath);
    } catch (const FileSystemError& exc) {
        report_write_error(r_fs->describe(fpath), exception_message(exc));
        return;
    }
    committed = true;

    // point the entries at the new archive
    try {
        mp_reader = std::make_shared<zip::ZipFileReader>(r_fs->open_read(fpath));
    } catch (std::exception& exc) {
        mp_reader.reset();
        report_write_error(r_fs->describe(fpath), exception_message(exc));
        return;
    }

    for (auto& [obj, name] : written) {
        auto p_ds = obj.data_source<impl::ZipFileEntry>();
        auto p_entry = mp_reader->find(name);
        ASSERT(p_entry != nullptr);
        p_ds->mp_reader = mp_reader;
        p_ds->m_index = size_t(p_entry - mp_reader->entries().data());
    }
}

inline
void ZipFile::free_resources() {
    mp_reader.reset();
}

inline
void impl::ZipFileEntry::read(const Object& target) {
    auto fpath = require_path(target);
    auto r_reg = get_registry(target);
    auto r_ser = r_reg->get_serializer(fpath);
    ASSERT(r_ser);
    auto desc = get_fs(target)->describe(fpath);

    if (!mp_reader) {
        report_read_error(desc, "zip entry has not been saved");
        return;
    }

    Object obj;
    std::string error;
    try {
        const auto& entry = mp_reader->entries().at(m_index);
        auto p_stream = mp_reader->open(entry);
        auto& stream = *p_stream;
        obj = r_ser->read(stream, entry.size);

        bool failed = !stream.eof() && stream.fail();

        // read to the end, so the entry's CRC is checked
        if (!stream.eof()) {
            stream.clear();
            stream.ignore(std::numeric_limits<std::streamsize>::max());
        }

        if (!obj.is_valid()) {
            error = obj.to_str();
        } else if (failed) {
            error = "istream::fail";
        }
    } catch (std::exception& exc) {
        error = exception_message(exc);
    }

    if (error.empty()) {
        read_set(target, obj);
    } else {
        auto file_error = input_file_error(mp_reader->input());
        report_read_error(desc, file_error.empty()? error: file_error);
    }
}

} // namespace filesystem
} // namespace nodel
