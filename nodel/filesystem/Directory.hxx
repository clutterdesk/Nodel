/// @b License: @n Apache License v2.0
/// @copyright Robert Dunnagan
#pragma once

#include <nodel/filesystem/Registry.hxx>
#include <nodel/filesystem/File.hxx>

#include <nodel/support/string.hxx>
#include <nodel/support/Ref.hxx>
#include <nodel/core/algo.hxx>
#include <nodel/core/Object.hxx>
#include <nodel/core/uri.hxx>

#include <filesystem>
#include <fstream>
#include <regex>
#include <system_error>

#include <fmt/core.h>

namespace nodel {
namespace filesystem {

typedef std::function<bool(const Object&)> Predicate;


/////////////////////////////////////////////////////////////////////////////
/// DataSource for filesystem directories
/////////////////////////////////////////////////////////////////////////////
class SubDirectory : public DataSource
{
  public:
    SubDirectory(Origin origin) : DataSource(Kind::COMPLETE, Object::OMAP, origin, Multilevel::YES) {}

    DataSource* new_instance(const Object& target, Origin origin) const override { return new SubDirectory(origin); }

    void configure(const Object& uri) override { DataSource::configure(uri); }

    void read_type(const Object&) override { assert (false); } // TODO: remove, later
    void read(const Object& target) override;
    void write(const Object& target, const Object&, const Object&) override;

    DataSource* resolve_data_source(const Object& parent, const Key& key, const Object& value) const override;

    void set_registry(Ref<Registry> r_reg) { mr_registry = r_reg; }
    Ref<Registry> registry() const         { return mr_registry; }

  protected:
    Ref<Registry> mr_registry;
};


/////////////////////////////////////////////////////////////////////////////
/// DataSource to use for filesystem directory
/////////////////////////////////////////////////////////////////////////////
class Directory : public SubDirectory
{
  public:
    Directory(Ref<Registry> r_registry, const std::filesystem::path& path, Origin origin)
      : SubDirectory(origin), m_path(path) {
        mr_registry = r_registry;
    }

    Directory(Ref<Registry> r_registry, Origin origin) : Directory(r_registry, {}, origin) {}

    DataSource* new_instance(const Object& target, Origin origin) const override {
        return new Directory(mr_registry, m_path, origin);
    }

    void configure(const Object& uri) override;

    std::filesystem::path path() const { return m_path; }

  private:
    std::filesystem::path m_path;
};


inline
bool is_dir(const Object& obj) {
    return obj.data_source<SubDirectory>() != nullptr;
}

inline
bool is_file(const Object& obj) {
    return obj.data_source<File>() != nullptr;
}

inline
bool is_fs(const Object& obj) {
    return is_dir(obj) || is_file(obj);
}

inline
bool is_fs_root(const Object& obj) {
    return obj.data_source<Directory>() != nullptr;
}

inline
Object find_fs_root(const Object& obj) {
    return algo::find_first(obj.iter_ancestor(), is_fs_root);
}

inline
Ref<Registry> get_registry(const Object& obj) {
    auto head_anc = find_fs_root(obj);
    if (head_anc.is_empty()) return {};
    auto& head_ds = *(head_anc.data_source<Directory>());
    return head_ds.registry();
}

inline
std::filesystem::path path(const Object& obj) {
    auto head_anc = find_fs_root(obj);
    if (head_anc.is_empty()) return {};

    auto p_dsrc = head_anc.data_source<Directory>();
    if (p_dsrc == nullptr) return {};

    std::filesystem::path fpath = p_dsrc->path();

    for (auto& key : obj.path(head_anc.parent()))
        fpath /= key.to_str();

    return fpath;
}

/// Like @ref path, but throws if the object is not attached to a filesystem root,
/// which happens to references held across a reset of an ancestor.
inline
std::filesystem::path require_path(const Object& obj) {
    if (find_fs_root(obj).is_empty())
        throw NodelException("Object is not attached to a filesystem root (was an ancestor reset?)");
    return path(obj);
}

#include "SerialFileImpl.hxx"

// TODO: move to predicate.h?
struct RegexFilter
{
    RegexFilter(String&& regex) : m_regex{std::forward<String>(regex)} {}
    bool operator () (const Object& obj) {
        return std::regex_match(path(obj).filename().string(), m_regex);
    }
    std::regex m_regex;
};

inline
Predicate make_regex_filter(String&& regex) {
    return RegexFilter{std::forward<String>(regex)};
}


inline
void SubDirectory::read(const Object& target) {
    auto fpath = require_path(target);
    auto r_reg = get_registry(target);
    // TODO: handle directory_iterator failure
    for (const auto& entry : std::filesystem::directory_iterator(fpath)) {
        auto fname = entry.path().filename().string();
        auto p_ds = r_reg->create(target, entry.path(), DataSource::Origin::SOURCE, entry.is_directory());
        if (p_ds != nullptr) {
            p_ds->set_options(options());
            read_set(target, fname, p_ds);
        }
    }
}

inline
bool looks_like_directory(const Ref<Registry>& r_reg, const std::filesystem::path& path, const Object& obj) {
    if (!nodel::is_map(obj)) return false;
    if (!r_reg->has_association(path)) return true;
    auto p_ds = r_reg->create_if_defined(obj, path, DataSource::Origin::MEMORY);
    return dynamic_cast<SubDirectory*>(p_ds);
}

inline
void SubDirectory::write(const Object& target, const Object& cache, const Object&) {
    auto fpath = require_path(target);
    auto r_reg = get_registry(target);

    // create, if necessary
    if (!std::filesystem::exists(fpath)) {
        std::filesystem::create_directory(fpath);
    }

    // apply correct data-source to new files/directories
    // - An item may already have a data-source, which need not be a File or SubDirectory
    //   (for example, a hash table DB), if it was resolved when the item was assigned.
    for (auto& item: cache.iter_items()) {
        if (!has_data_source(item.second)) {
            auto& key = item.first;
            auto obj = item.second;
            auto item_fpath = fpath / key.to_str();

            auto p_ds = r_reg->create_if_defined(target, item_fpath, DataSource::Origin::MEMORY);
            if (p_ds == nullptr && looks_like_directory(r_reg, item_fpath, obj))
                p_ds = r_reg->create(target, item_fpath, DataSource::Origin::MEMORY, true);

            if (p_ds == nullptr) {
                std::stringstream ss;
                ss << "No association for object with path: " << item_fpath.string();
                report_write_error(ss.str());
                return;
            }

            p_ds->set_options(options());
            p_ds->bind(obj);
        }
    }

    // find deleted files and directories
    std::vector<std::filesystem::path> deleted;
    for (const auto& entry : std::filesystem::directory_iterator(fpath)) {
        auto fname = entry.path().filename().string();
        if (cache.get(fname) == nil)
            deleted.push_back(entry.path());
    }

    // perform deletes
    std::vector<std::filesystem::path> failed_deletes;
    for (auto& deleted : deleted) {
//        DEBUG("Removing directory: {}", deleted.string());
        std::error_code ec;
        std::filesystem::remove_all(deleted, ec);
        if (ec) report_write_error(ec.message());
    }
}

inline
DataSource* SubDirectory::resolve_data_source(const Object& parent, const Key& key, const Object& value) const {
    // Use the registry to determine the correct DataSource for the value
    auto parent_fpath = require_path(parent);
    auto r_reg = get_registry(parent);
    auto item_fpath = parent_fpath / key.to_str();
    // Use directory/file detection logic as in write()
    auto p_ds = r_reg->create_if_defined(parent, item_fpath, DataSource::Origin::MEMORY);
    if (p_ds == nullptr && looks_like_directory(r_reg, item_fpath, value))
        p_ds = r_reg->create(parent, item_fpath, DataSource::Origin::MEMORY, true);
    return p_ds;
}

inline
void Directory::configure(const Object& uri) {
    SubDirectory::configure(uri);

    auto path = uri.get("path"_key);
    auto query_path = uri.get("query.path"_path);
    if (path.size() > 0 && query_path.size() > 0)
        throw NodelException("URI specifies path twice");
    if (query_path.size() > 0)
        path = uri.get("query.path"_path);
    if (path != nil) m_path = path.to_str();
}

} // namespace filesystem
} // namespace nodel
