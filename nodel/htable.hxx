/// @b License: @n Apache License v2.0
/// @copyright Robert Dunnagan
#pragma once

#include <nodel/htable/DB.hxx>
#include <nodel/filesystem.hxx>
#include <nodel/support/logging.hxx>

#include <filesystem>
#include <stdexcept>
#include <string>

namespace nodel::htable {

struct Options
{
    void configure(const URI& uri) {
        base.configure(uri);
    }

    DataSource::Options base;
    bool sync = false;          ///< Make each save durable (see DB::set_sync).
    std::string ext = ".htbl";

    /// The number of hash entries of new files (see pow2::HashTable).
    /// Existing files keep the number they were created with.
    uint64_t entry_count = default_entry_count;
};

namespace detail {

/// @throw std::invalid_argument if @p entry_count is zero.
inline
void check_entry_count(uint64_t entry_count) {
    if (entry_count == 0)
        throw std::invalid_argument("hash table entry_count must be positive");
}

/// Returns a new DB configured with @p options and @p entry_count.
inline
DataSource* new_db(uint64_t entry_count, DataSource::Origin origin, const Options& options) {
    auto p_ds = new htable::DB(origin);
    p_ds->set_options(options.base);
    p_ds->set_sync(options.sync);
    p_ds->set_entry_count(entry_count);
    return p_ds;
}

} // namespace detail

/////////////////////////////////////////////////////////////////////////////
/// Returns the number of hash entries for a new hash table bound with
/// @p uri: the @c entry_count query parameter, as in
/// @c htable://?path=data.htbl&entry_count=4096, or @p default_entry_count.
/// - An existing file keeps its own number of entries.
/// @throw std::invalid_argument if the query parameter is not a positive
///   integer.
/////////////////////////////////////////////////////////////////////////////
inline
uint64_t entry_count_of(const URI& uri, uint64_t default_entry_count) {
    auto param = uri.get("query.entry_count"_path);
    if (param == nil)
        return default_entry_count;

    auto str = param.to_str();
    size_t end = 0;
    uint64_t value = 0;
    try { value = std::stoull(str, &end); } catch (const std::exception&) { end = 0; }
    if (end == 0 || end != str.size() || str[0] == '-' || value == 0)
        throw std::invalid_argument("hash table entry_count must be a positive integer, not '" + str + "'");
    return value;
}

/////////////////////////////////////////////////////////////////////////////
/// Enable and configure the URI "htable" scheme.
/// - Enable binding URI with the "htable" scheme using nodel::bind(const String& uri_spec, ...).
/// - Create a file association for ".htbl" in the default registry.
/// - The number of hash entries of a new file is the @c entry_count URI
///   query parameter, if given, otherwise @c options.entry_count (see
///   entry_count_of).
/// @throw std::invalid_argument if @c options.entry_count is zero.
/// @see nodel::bind(const String&, Object)
/////////////////////////////////////////////////////////////////////////////
inline
void configure(Options options={}) {
    detail::check_entry_count(options.entry_count);

    register_uri_scheme("htable", [options] (const URI& uri, DataSource::Origin origin) -> DataSource* {
        return detail::new_db(entry_count_of(uri, options.entry_count), origin, options);
    });

    filesystem::default_registry().associate(options.ext,
        [options] (const Object&, const std::filesystem::path&, DataSource::Origin origin) -> DataSource* {
            return detail::new_db(options.entry_count, origin, options);
        });
}

/////////////////////////////////////////////////////////////////////////////
/// Register a file extension to recognize hash table files.
/// This function can be used to customize the extension used in a single tree, when that
/// extension is different from the default extension.
/// @param fs_obj A filesystem object.
/// @param ext The file extension, including the leading period.
/// @param entry_count The number of hash entries of new files.  Existing
///   files keep their own.
/// @note The extension is registered for the entire tree.
/// @throw std::invalid_argument if @p entry_count is zero.
/////////////////////////////////////////////////////////////////////////////
inline
void register_file_extension(const Object& fs_obj, const std::string& ext = ".htbl",
                             uint64_t entry_count = default_entry_count) {
    Ref<filesystem::Registry> r_reg = filesystem::get_registry(fs_obj);
    if (!r_reg) {
        WARN("Argument must be a filesystem directory object.");
        return;
    }
    detail::check_entry_count(entry_count);
    r_reg->associate(ext, [entry_count] (const Object&, const std::filesystem::path&, DataSource::Origin origin) -> DataSource* {
        return detail::new_db(entry_count, origin, Options{});
    });
}

} // namespace nodel::htable
