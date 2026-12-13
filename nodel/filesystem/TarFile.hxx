/// @b License: @n Apache License v2.0
/// @copyright Robert Dunnagan
#pragma once

#include <nodel/core/Object.hxx>
#include <nodel/filesystem/Directory.hxx>
#include <nodel/support/Finally.hxx>
#include <nodel/tar.hxx>

#include <algorithm>
#include <cctype>
#include <memory>
#include <queue>
#include <sstream>
#include <system_error>

namespace nodel {
namespace filesystem {

/////////////////////////////////////////////////////////////////////////////
/// A tar archive, optionally compressed with gzip.
/// - The archive is gzip-compressed when it's saved if its extension is
///   ".tgz" or ".gz", or if it was compressed when it was read.
/// - Only regular files with a registered serializer become entries; links,
///   devices and other special files are ignored.  Leading "/" and "."
///   elements of entry names are ignored.
/////////////////////////////////////////////////////////////////////////////
class TarFile : public File
{
  public:
    TarFile(Origin origin) : File(Kind::COMPLETE, Object::OMAP, origin, Multilevel::YES) { set_mode(mode() | Mode::INHERIT); }
    TarFile()              : TarFile(Origin::MEMORY) {}

    DataSource* new_instance(const Object& target, Origin origin) const override { return new TarFile(origin); }

    void read(const Object& target) override;
    void write(const Object& target, const Object& cache, const Object&) override;

  protected:
    void free_resources() override;

  private:
    tar::Compression compression(const std::filesystem::path& fpath) const;

    std::shared_ptr<tar::TarFileReader> mp_reader;
};


namespace impl {

class TarFileEntry : public File
{
  public:
    TarFileEntry(const std::shared_ptr<tar::TarFileReader>& p_reader, size_t index, Origin origin)
    : File(Kind::COMPLETE, origin, Multilevel::NO), mp_reader{p_reader}, m_index{index}
    { set_mode(mode() | Mode::INHERIT); }

    TarFileEntry(const std::shared_ptr<tar::TarFileReader>& p_reader, size_t index)
    : TarFileEntry(p_reader, index, DataSource::Origin::SOURCE) {}

    DataSource* new_instance(const Object& target, Origin origin) const override {
        return new TarFileEntry(mp_reader, m_index, origin);
    }

    void read(const Object& target) override;
    void write(const Object& target, const Object& cache, const Object&) override {}

  private:
    std::shared_ptr<tar::TarFileReader> mp_reader;  ///< null for an entry not yet saved
    size_t m_index;

  friend class nodel::filesystem::TarFile;
};

}  // namespace impl


inline
tar::Compression TarFile::compression(const std::filesystem::path& fpath) const {
    auto ext = fpath.extension().string();
    std::transform(ext.begin(), ext.end(), ext.begin(), [] (unsigned char c) { return (char)std::tolower(c); });
    if (ext == ".tgz" || ext == ".gz") return tar::Compression::GZIP;
    if (mp_reader) return mp_reader->compression();
    return tar::Compression::NONE;
}

inline
void TarFile::read(const Object& target) {
    ASSERT(!mp_reader);

    auto fpath = require_path(target);
    auto r_reg = get_registry(target);
    auto r_fs = get_fs(target);

    try {
        mp_reader = std::make_shared<tar::TarFileReader>(r_fs->open_read(fpath));
    } catch (std::exception& exc) {
        throw NodelException(fs_error_message(r_fs, fpath, exc));
    }

    OrderedMap tar_map;
    const auto& entries = mp_reader->entries();
    for (size_t i=0; i<entries.size(); ++i)
    {
        const auto& entry = entries[i];
        if (!entry.is_file()) continue;
        if (mp_reader->find(entry.name) != &entry) continue;  // replaced by a later entry

        // split the name, ignoring empty and "." elements
        std::vector<std::string> elems;
        std::string_view name = entry.name;
        while (!name.empty()) {
            auto slash = name.find('/');
            auto elem = name.substr(0, slash);
            if (!elem.empty() && elem != ".") elems.emplace_back(elem);
            name = (slash == std::string_view::npos)? std::string_view{}: name.substr(slash + 1);
        }
        if (elems.empty()) continue;

        std::filesystem::path fpath{elems.back()};
        auto r_ser = r_reg->get_serializer(fpath);
        if (!r_ser) continue;

        auto p_ds = new impl::TarFileEntry(mp_reader, i);
        p_ds->set_options(options());

        Key first_key = elems[0];
        if (elems.size() == 1) {
            tar_map[first_key] = p_ds;
        } else {
            KeyList keys;
            for (size_t k = 1; k < elems.size(); ++k) keys.push_back(elems[k]);
            Object& child = tar_map[first_key];
            if (child.is_empty()) child.set(Object::OMAP);
            if (keys.size() == 1) {
                tar_map[first_key].set(keys[0], p_ds);
            } else {
                tar_map[first_key].set(OPath{keys}, p_ds);
            }
        }
    }

    for (auto& item : tar_map) {
        read_set(target, item.first, item.second);
    }
}

inline
void TarFile::write(const Object& target, const Object& cache, const Object& save_options) {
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
        tar::TarFileWriter writer{*p_out, compression(fpath)};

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

            auto p_ds = obj.data_source<impl::TarFileEntry>();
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
                    p_ds = new impl::TarFileEntry(nullptr, 0, Origin::MEMORY);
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
        mp_reader = std::make_shared<tar::TarFileReader>(r_fs->open_read(fpath));
    } catch (std::exception& exc) {
        mp_reader.reset();
        report_write_error(r_fs->describe(fpath), exception_message(exc));
        return;
    }

    for (auto& [obj, name] : written) {
        auto p_ds = obj.data_source<impl::TarFileEntry>();
        auto p_entry = mp_reader->find(name);
        ASSERT(p_entry != nullptr);
        p_ds->mp_reader = mp_reader;
        p_ds->m_index = size_t(p_entry - mp_reader->entries().data());
    }
}

inline
void TarFile::free_resources() {
    mp_reader.reset();
}

inline
void impl::TarFileEntry::read(const Object& target) {
    auto fpath = require_path(target);
    auto r_reg = get_registry(target);
    auto r_ser = r_reg->get_serializer(fpath);
    ASSERT(r_ser);
    auto desc = get_fs(target)->describe(fpath);

    if (!mp_reader) {
        report_read_error(desc, "tar entry has not been saved");
        return;
    }

    Object obj;
    std::string error;
    try {
        const auto& entry = mp_reader->entries().at(m_index);
        auto p_stream = mp_reader->open(entry);
        auto& stream = *p_stream;
        obj = r_ser->read(stream, entry.size);

        if (!obj.is_valid()) {
            error = obj.to_str();
        } else if (!stream.eof() && stream.fail()) {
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
