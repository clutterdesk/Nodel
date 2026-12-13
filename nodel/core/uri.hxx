/// @b License: @n Apache License v2.0
/// @copyright Robert Dunnagan
#pragma once

#include <nodel/core/Object.hxx>
#include <nodel/support/types.hxx>
#include <regex>
#include <unordered_map>
#include <mutex>

namespace nodel {

class URI;

using DataSourceFactory = std::function<DataSource*(const URI& uri, DataSource::Origin origin)>;
using URIMap = std::unordered_map<String, DataSourceFactory>;

namespace impl {

struct URIRegistry
{
    std::mutex mutex;
    URIMap map;
};

/////////////////////////////////////////////////////////////////////////////
/// Returns the process-wide URI scheme registry.
/////////////////////////////////////////////////////////////////////////////
inline
URIRegistry& global_uri_registry() {
    static URIRegistry registry;
    return registry;
}

/////////////////////////////////////////////////////////////////////////////
/// Returns the *thread-local* cache of the global URI scheme registry.
/////////////////////////////////////////////////////////////////////////////
inline
URIMap& local_uri_map() {
    static thread_local URIMap map;
    return map;
}

} // namespace impl

class URI : public Object
{
  public:
    URI(const String& s) : Object{nil} { parse(s); }
    URI(const char* s)   : URI(String{s}) {}

    URI(const Object& obj) : Object{nil} {
        if (obj.type() == Object::STR) {
            parse(obj.as<String>());
        } else {
            throw WrongType{obj.type_name()};
        }
    }

  private:
    void parse(const String&);
    Object parse_uri_query(const String&);
};

inline
Object URI::parse_uri_query(const String& query) {
    Object result = Object::OMAP;
    auto it = query.cbegin();
    auto end = query.cend();
    std::string key;
    std::string val;
    std::string* p_target = &key;
    for (; it != end; ++it) {
        char c = *it;
        if (c == '=') {
            p_target = &val;
        } else if (c == '&' || c == ';') {
            p_target = &key;
            result.set(key, val);
            key.clear();
            val.clear();
        } else {
            p_target->push_back(c);
        }
    }
    if (key.size() != 0)
        result.set(key, val);
    return result;
}

inline
void URI::parse(const String& spec) {
    static std::regex uri_re{R"(([^:]+)://(([^@]+\@)?([^:/?#]*)(:(\d+))?)?((/[^?#]*)?(\?[^#]+)?(\#.*)?)?)"};

    std::smatch match;
    if (std::regex_match(spec, match, uri_re)) {
        (*(Object*)this) = Object{Object::OMAP};
        if (match[1].length() > 0) set("scheme"_key,   match[1].str());
        if (match[3].length() > 0) set("user"_key,     substr(match[3].str(), 0, -1));
        if (match[4].length() > 0) set("host"_key,     match[4].str());
        if (match[6].length() > 0) set("port"_key,     Object(match[6].str()).cast<Int>());
        if (match[8].length() > 0) set("path"_key,     match[8].str());
        if (match[9].length() > 0) set("query"_key,    parse_uri_query(match[9].str().substr(1)));
        if (match[10].length() > 0) set("fragment"_key, match[10].str().substr(1));
    } else {
        throw NodelException("invalid URI (expected scheme://[user@]host[:port][/path][?query]): " + spec);
    }
}

template <typename Func>
void register_uri_scheme(const String& scheme, Func&& func) {
    auto& global = impl::global_uri_registry();
    impl::local_uri_map()[scheme] = func;
    std::scoped_lock lock{global.mutex};
    global.map[scheme] = std::forward<Func>(func);
}

inline
void remove_uri_scheme(const String& scheme) {
    auto& global = impl::global_uri_registry();
    impl::local_uri_map().erase(scheme);
    std::scoped_lock lock{global.mutex};
    global.map.erase(scheme);
}

inline
DataSourceFactory lookup_uri_scheme(const String& scheme) {
    auto& global = impl::global_uri_registry();
    auto& local_uri_map = impl::local_uri_map();
    if (local_uri_map.size() == 0) {
        std::scoped_lock lock{global.mutex};
        local_uri_map = global.map;
        if (auto it = local_uri_map.find(scheme); it != local_uri_map.end())
            return std::get<1>(*it);
    } else {
        // If scheme is not found in local_uri_map, it might have been registered after the first
        // lookup for this thread.  In that case, we check the global_uri_map, with locking, and
        // then update the local_uri_map.
        auto it = local_uri_map.find(scheme);
        if (it != local_uri_map.end()) {
            return std::get<1>(*it);
        } else {
            std::scoped_lock lock{global.mutex};
            it = global.map.find(scheme);
            if (it != global.map.end()) {
                local_uri_map = global.map;
                return std::get<1>(*it);
            }
        }
    }
    return {};
}


inline
URI operator ""_uri(const char* str, size_t size) {
    return URI{String{str, size}};
}

} // namespace nodel
