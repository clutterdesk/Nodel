/// @b License: @n Apache License v2.0
/// @copyright Robert Dunnagan
#pragma once

#include <nodel/htbl/DB.hxx>
#include <nodel/filesystem.hxx>
#include <nodel/support/logging.hxx>

#include <filesystem>
#include <stdexcept>
#include <string>

namespace nodel::htbl {

struct Options
{
    void configure(const URI& uri) {
        base.configure(uri);
    }

    DataSource::Options base;
    bool sync = false;          ///< Make each save durable (see DB::set_sync).
    std::string ext = ".htbl";

    /// The hash table page size, in bytes, of new files (see
    /// HashTable::valid_page_size).  Existing files keep their own.
    uint64_t page_size = default_page_size;
};

namespace detail {

/// @throw std::invalid_argument if @p page_size is not a valid page size
///   (see HashTable::valid_page_size).
inline
void check_page_size(uint64_t page_size) {
    if (!HashTable::valid_page_size(page_size))
        throw std::invalid_argument("hash table page_size must be a power of two from " +
                                    std::to_string(HashTable::min_page_size) + " to " +
                                    std::to_string(HashTable::max_page_size) + ", not " +
                                    std::to_string(page_size));
}

/// Returns a new DB for the file at @p path, if given, configured with
/// @p options and @p page_size.
inline
DataSource* new_db(const std::filesystem::path& path, uint64_t page_size,
                   DataSource::Origin origin, const Options& options) {
    auto p_ds = new htbl::DB(path, origin);
    p_ds->set_options(options.base);
    p_ds->set_sync(options.sync);
    p_ds->set_page_size(page_size);
    return p_ds;
}

} // namespace detail

/////////////////////////////////////////////////////////////////////////////
/// Returns the page size, in bytes, of a new hash table bound with
/// @p uri: the @c page_size query parameter, as in
/// @c htbl://?path=data.htbl&page_size=4096, or @p default_page_size.
/// - An existing file keeps its own page size.
/// @throw std::invalid_argument if the query parameter is not a valid page
///   size (see HashTable::valid_page_size).
/////////////////////////////////////////////////////////////////////////////
inline
uint64_t page_size_of(const URI& uri, uint64_t default_page_size) {
    auto param = uri.get("query.page_size"_path);
    if (param == nil)
        return default_page_size;

    auto str = param.to_str();
    size_t end = 0;
    uint64_t value = 0;
    try { value = std::stoull(str, &end); } catch (const std::exception&) { end = 0; }
    if (end == 0 || end != str.size() || str[0] == '-' || value == 0)
        throw std::invalid_argument("hash table page_size must be a positive integer, not '" + str + "'");
    detail::check_page_size(value);
    return value;
}

/////////////////////////////////////////////////////////////////////////////
/// Enable and configure the URI "htbl" scheme.
/// - Enable binding URI with the "htbl" scheme using nodel::bind(const String& uri_spec, ...).
/// - Create a file association for ".htbl" in the default registry.
/// - The hash table page size of a new file is the @c page_size URI
///   query parameter, if given, otherwise @c options.page_size (see
///   page_size_of).
/// @throw std::invalid_argument if @c options.page_size is not valid.
/// @see nodel::bind(const String&, Object)
/////////////////////////////////////////////////////////////////////////////
inline
void configure(Options options={}) {
    detail::check_page_size(options.page_size);

    register_uri_scheme("htbl", [options] (const URI& uri, DataSource::Origin origin) -> DataSource* {
        return detail::new_db({}, page_size_of(uri, options.page_size), origin, options);
    });

    filesystem::default_registry().associate(options.ext,
        [options] (const Object&, const std::filesystem::path& path, DataSource::Origin origin) -> DataSource* {
            return detail::new_db(path, options.page_size, origin, options);
        });
}

/////////////////////////////////////////////////////////////////////////////
/// Register a file extension to recognize hash table files.
/// This function can be used to customize the extension used in a single tree, when that
/// extension is different from the default extension.
/// @param fs_obj A filesystem object.
/// @param ext The file extension, including the leading period.
/// @param page_size The hash table page size of new files.  Existing
///   files keep their own.
/// @note The extension is registered for the entire tree.
/// @throw std::invalid_argument if @p page_size is not valid.
/////////////////////////////////////////////////////////////////////////////
inline
void register_file_extension(const Object& fs_obj, const std::string& ext = ".htbl",
                             uint64_t page_size = default_page_size) {
    Ref<filesystem::Registry> r_reg = filesystem::get_registry(fs_obj);
    if (!r_reg) {
        WARN("Argument must be a filesystem directory object.");
        return;
    }
    detail::check_page_size(page_size);
    r_reg->associate(ext, [page_size] (const Object&, const std::filesystem::path& path, DataSource::Origin origin) -> DataSource* {
        return detail::new_db(path, page_size, origin, Options{});
    });
}

} // namespace nodel::htbl
