/// @b License: @n Apache License v2.0
/// @copyright Robert Dunnagan
#pragma once

#include <nodel/htbl/DB.hxx>
#include <nodel/filesystem.hxx>
#include <nodel/support/logging.hxx>

#include <filesystem>
#include <limits>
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

    /// If greater than 0, a file is defragmented just before it is opened
    /// if its fragmentation is greater than this (see
    /// DB::set_auto_defrag_ratio).
    double auto_defrag_ratio = 0.0;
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

/// @throw std::invalid_argument if @p ratio is negative or not a number.
inline
void check_auto_defrag_ratio(double ratio) {
    if (!(ratio >= 0.0))
        throw std::invalid_argument("hash table auto_defrag_ratio must not be negative, not " +
                                    std::to_string(ratio));
}

/// Returns a new DB for the file at @p path, if given, configured with
/// @p options, @p page_size and @p auto_defrag_ratio.
inline
DataSource* new_db(const std::filesystem::path& path, uint64_t page_size, double auto_defrag_ratio,
                   DataSource::Origin origin, const Options& options) {
    auto p_ds = new htbl::DB(path, origin);
    p_ds->set_options(options.base);
    p_ds->set_sync(options.sync);
    p_ds->set_page_size(page_size);
    p_ds->set_auto_defrag_ratio(auto_defrag_ratio);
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
/// Returns the auto defragmentation ratio of a hash table bound with
/// @p uri: the @c auto_defrag_ratio query parameter, as in
/// @c htbl://?path=data.htbl&auto_defrag_ratio=0.5, or
/// @p default_ratio (see DB::set_auto_defrag_ratio).
/// @throw std::invalid_argument if the query parameter is not a
///   non-negative number.
/////////////////////////////////////////////////////////////////////////////
inline
double auto_defrag_ratio_of(const URI& uri, double default_ratio) {
    auto param = uri.get("query.auto_defrag_ratio"_path);
    if (param == nil)
        return default_ratio;

    auto str = param.to_str();
    size_t end = 0;
    double value = 0.0;
    try { value = std::stod(str, &end); } catch (const std::exception&) { end = 0; }
    if (end == 0 || end != str.size() || !(value >= 0.0) || value == std::numeric_limits<double>::infinity())
        throw std::invalid_argument("hash table auto_defrag_ratio must be a non-negative number, not '" + str + "'");
    return value;
}

/////////////////////////////////////////////////////////////////////////////
/// Enable and configure the URI "htbl" scheme.
/// - Enable binding URI with the "htbl" scheme using nodel::bind(const String& uri_spec, ...).
/// - Create a file association for ".htbl" in the default registry.
/// - The hash table page size of a new file is the @c page_size URI
///   query parameter, if given, otherwise @c options.page_size (see
///   page_size_of).
/// - The auto defragmentation ratio is the @c auto_defrag_ratio URI query
///   parameter, if given, otherwise @c options.auto_defrag_ratio (see
///   auto_defrag_ratio_of).
/// @throw std::invalid_argument if @c options.page_size or
///   @c options.auto_defrag_ratio is not valid.
/// @see nodel::bind(const String&, Object)
/////////////////////////////////////////////////////////////////////////////
inline
void configure(Options options={}) {
    detail::check_page_size(options.page_size);
    detail::check_auto_defrag_ratio(options.auto_defrag_ratio);

    register_uri_scheme("htbl", [options] (const URI& uri, DataSource::Origin origin) -> DataSource* {
        return detail::new_db({}, page_size_of(uri, options.page_size),
                              auto_defrag_ratio_of(uri, options.auto_defrag_ratio), origin, options);
    });

    filesystem::default_registry().associate(options.ext,
        [options] (const Object&, const std::filesystem::path& path, DataSource::Origin origin) -> DataSource* {
            return detail::new_db(path, options.page_size, options.auto_defrag_ratio, origin, options);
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
/// @param auto_defrag_ratio If greater than 0, a file is defragmented just
///   before it is opened if its fragmentation is greater than this (see
///   DB::set_auto_defrag_ratio).
/// @note The extension is registered for the entire tree.
/// @throw std::invalid_argument if @p page_size or @p auto_defrag_ratio is
///   not valid.
/////////////////////////////////////////////////////////////////////////////
inline
void register_file_extension(const Object& fs_obj, const std::string& ext = ".htbl",
                             uint64_t page_size = default_page_size, double auto_defrag_ratio = 0.0) {
    Ref<filesystem::Registry> r_reg = filesystem::get_registry(fs_obj);
    if (!r_reg) {
        WARN("Argument must be a filesystem directory object.");
        return;
    }
    detail::check_page_size(page_size);
    detail::check_auto_defrag_ratio(auto_defrag_ratio);
    r_reg->associate(ext, [page_size, auto_defrag_ratio] (const Object&, const std::filesystem::path& path,
                                                          DataSource::Origin origin) -> DataSource* {
        return detail::new_db(path, page_size, auto_defrag_ratio, origin, Options{});
    });
}

} // namespace nodel::htbl
