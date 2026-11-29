/// @b License: @n Apache License v2.0
/// @copyright Robert Dunnagan
#pragma once

#include <nodel/htable/DB.hxx>
#include <nodel/filesystem.hxx>
#include <nodel/support/logging.hxx>

namespace nodel::htable {

struct Options
{
    void configure(const URI& uri) {
        base.configure(uri);
    }

    DataSource::Options base;
    bool sync = false;          ///< Make each save durable (see DB::set_sync).
    std::string ext = ".htbl";
};

/////////////////////////////////////////////////////////////////////////////
/// Enable and configure the URI "htable" scheme.
/// - Enable binding URI with the "htable" scheme using nodel::bind(const String& uri_spec, ...).
/// - Create a file association for ".htbl" in the default registry.
/// @see nodel::bind(const String&, Object)
/////////////////////////////////////////////////////////////////////////////
inline
void configure(Options options={}) {
    register_uri_scheme("htable", [options] (const URI& uri, DataSource::Origin origin) -> DataSource* {
        auto p_ds = new htable::DB(origin);
        p_ds->set_options(options.base);
        p_ds->set_sync(options.sync);
        return p_ds;
    });

    filesystem::default_registry().associate<htable::DB>(options.ext);
}

/////////////////////////////////////////////////////////////////////////////
/// Register a file extension to recognize hash table files.
/// This function can be used to customize the extension used in a single tree, when that
/// extension is different from the default extension.
/// @param fs_obj A filesystem object.
/// @param ext The file extension, including the leading period.
/// @note The extension is registered for the entire tree.
/////////////////////////////////////////////////////////////////////////////
inline
void register_file_extension(const Object& fs_obj, const std::string& ext = ".htbl") {
    Ref<filesystem::Registry> r_reg = filesystem::get_registry(fs_obj);
    if (!r_reg) {
        WARN("Argument must be a filesystem directory object.");
        return;
    }
    r_reg->associate<htable::DB>(ext);
}

} // namespace nodel::htable
