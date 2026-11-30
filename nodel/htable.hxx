/// @b License: @n Apache License v2.0
/// @copyright Robert Dunnagan
#pragma once

#include <nodel/htable/DB.hxx>
#include <nodel/filesystem.hxx>
#include <nodel/support/logging.hxx>

#include <filesystem>
#include <fstream>
#include <optional>
#include <stdexcept>
#include <string>
#include <type_traits>

namespace nodel::htable {

struct Options
{
    void configure(const URI& uri) {
        base.configure(uri);
    }

    DataSource::Options base;
    bool sync = false;          ///< Make each save durable (see DB::set_sync).
    std::string ext = ".htbl";

    /// The block size width of new files: 2, 4 or 8 bytes (see BlockFile).
    /// Narrower widths save space per block, but limit the size of a key /
    /// value pair and of the table (see HashTable).  Existing files are
    /// opened with the width they were created with.
    size_t size_bytes = 8;
};

namespace detail {

/// Calls @p func with a value of type std::integral_constant<size_t, N>,
/// where N is @p size_bytes, and returns its result.
/// @throw std::invalid_argument if @p size_bytes is not 2, 4 or 8.
template <class Func>
auto with_size_bytes(size_t size_bytes, Func&& func) {
    switch (size_bytes) {
        case 2: return func(std::integral_constant<size_t, 2>{});
        case 4: return func(std::integral_constant<size_t, 4>{});
        case 8: return func(std::integral_constant<size_t, 8>{});
        default:
            throw std::invalid_argument("hash table size_bytes must be 2, 4 or 8, not " + std::to_string(size_bytes));
    }
}

/// Returns a new DB<size_bytes>.
inline
DataSource* new_db(size_t size_bytes, DataSource::Origin origin, const Options& options) {
    return with_size_bytes(size_bytes, [&] (auto n) -> DataSource* {
        auto p_ds = new htable::DB<decltype(n)::value>(origin);
        p_ds->set_options(options.base);
        p_ds->set_sync(options.sync);
        return p_ds;
    });
}

} // namespace detail

/////////////////////////////////////////////////////////////////////////////
/// Returns the block size width recorded in the header of the hash table
/// file at @p path, or nothing if the file does not exist, is empty, is not
/// a block file, or records a width other than 2, 4 or 8.
/// - In the last two cases, the DB that opens the file reports the error.
/////////////////////////////////////////////////////////////////////////////
inline
std::optional<size_t> size_bytes_of(const std::filesystem::path& path) {
    std::ifstream in{path, std::ios::binary};
    FileHeader hdr{};
    if (!in.read(reinterpret_cast<char*>(&hdr), sizeof(hdr)) || hdr.magic != FileHeader::magic_value)
        return std::nullopt;
    if (hdr.size_bytes != 2 && hdr.size_bytes != 4 && hdr.size_bytes != 8)
        return std::nullopt;
    return hdr.size_bytes;
}

/////////////////////////////////////////////////////////////////////////////
/// Returns the block size width for a hash table bound with @p uri, which is,
/// in order of precedence:
/// - The @c size_bytes query parameter, as in
///   @c htable://?path=data.htbl&size_bytes=4.
/// - The width of the existing file named by the URI.
/// - @p default_size_bytes.
/// @throw std::invalid_argument if the query parameter is not an integer.
/////////////////////////////////////////////////////////////////////////////
inline
size_t size_bytes_of(const URI& uri, size_t default_size_bytes) {
    if (auto param = uri.get("query.size_bytes"_path); param != nil) {
        auto str = param.to_str();
        size_t end = 0;
        size_t value = 0;
        try { value = std::stoul(str, &end); } catch (const std::exception&) { end = 0; }
        if (end == 0 || end != str.size())
            throw std::invalid_argument("hash table size_bytes must be an integer, not '" + str + "'");
        return value;
    }

    auto path = uri.get("path"_key);
    if (path == nil || path.size() == 0)
        path = uri.get("query.path"_path);
    if (path != nil && path.size() > 0)
        if (auto size_bytes = size_bytes_of(std::filesystem::path{path.to_str()}))
            return *size_bytes;

    return default_size_bytes;
}

/////////////////////////////////////////////////////////////////////////////
/// Enable and configure the URI "htable" scheme.
/// - Enable binding URI with the "htable" scheme using nodel::bind(const String& uri_spec, ...).
/// - Create a file association for ".htbl" in the default registry.
/// - The block size width of each DB is chosen when it is bound: see
///   size_bytes_of(const URI&, size_t) for the scheme.  A file found through
///   the association is opened with its own width, and a new one is created
///   with @c options.size_bytes.
/// @throw std::invalid_argument if @c options.size_bytes is not 2, 4 or 8.
/// @see nodel::bind(const String&, Object)
/////////////////////////////////////////////////////////////////////////////
inline
void configure(Options options={}) {
    detail::with_size_bytes(options.size_bytes, [] (auto) {});  // validate

    register_uri_scheme("htable", [options] (const URI& uri, DataSource::Origin origin) -> DataSource* {
        return detail::new_db(size_bytes_of(uri, options.size_bytes), origin, options);
    });

    filesystem::default_registry().associate(options.ext,
        [options] (const Object&, const std::filesystem::path& path, DataSource::Origin origin) -> DataSource* {
            return detail::new_db(size_bytes_of(path).value_or(options.size_bytes), origin, options);
        });
}

/////////////////////////////////////////////////////////////////////////////
/// Register a file extension to recognize hash table files.
/// This function can be used to customize the extension used in a single tree, when that
/// extension is different from the default extension.
/// @param fs_obj A filesystem object.
/// @param ext The file extension, including the leading period.
/// @param size_bytes The block size width of new files (see Options::size_bytes).
///   Existing files are opened with their own width.
/// @note The extension is registered for the entire tree.
/// @throw std::invalid_argument if @p size_bytes is not 2, 4 or 8.
/////////////////////////////////////////////////////////////////////////////
inline
void register_file_extension(const Object& fs_obj, const std::string& ext = ".htbl", size_t size_bytes = 8) {
    Ref<filesystem::Registry> r_reg = filesystem::get_registry(fs_obj);
    if (!r_reg) {
        WARN("Argument must be a filesystem directory object.");
        return;
    }
    detail::with_size_bytes(size_bytes, [] (auto) {});  // validate
    r_reg->associate(ext, [size_bytes] (const Object&, const std::filesystem::path& path, DataSource::Origin origin) -> DataSource* {
        return detail::new_db(size_bytes_of(path).value_or(size_bytes), origin, Options{});
    });
}

} // namespace nodel::htable
