/// @b License: @n Apache License v2.0
/// @copyright Robert Dunnagan
#pragma once

inline
void SerialFile::read(const Object& target) {
    auto fpath = require_path(target);
    auto r_fs = get_fs(target);

    std::unique_ptr<InputFile> p_in;
    try {
        p_in = r_fs->open_read(fpath);
    } catch (const FileSystemError& exc) {
        report_read_error(r_fs->describe(fpath), exception_message(exc));
        return;
    }

    auto& f_in = *p_in;
    Object obj = mr_serial->read(f_in, p_in->size());
    if (f_in.bad()) {  // an I/O error, which may also have made the data invalid
        report_read_error(r_fs->describe(fpath), p_in->error_message());
    } else if (!obj.is_valid()) {
        report_read_error(r_fs->describe(fpath), obj.to_str());
    } else if (!f_in.eof() && f_in.fail()) {
        report_read_error(r_fs->describe(fpath), "ostream::fail");
    } else {
        read_set(target, obj);
    }
}

inline
void SerialFile::write(const Object& target, const Object& cache, const Object& options) {
    auto fpath = require_path(target);
    auto r_fs = get_fs(target);

    try {
        auto p_out = r_fs->open_write(fpath, false);
        mr_serial->write(*p_out, cache, options);
        p_out->close();
    } catch (const FileSystemError& exc) {
        report_write_error(r_fs->describe(fpath), exception_message(exc));
    }
}
