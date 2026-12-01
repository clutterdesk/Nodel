/// @file
/// @b License: @n Apache License v2.0
/// @copyright Robert Dunnagan
#include <gtest/gtest.h>
#include <nodel/htable/HashMap.hxx>
#include <nodel/parser/json.hxx>

#include <cmath>
#include <cstring>
#include <filesystem>
#include <limits>
#include <map>
#include <string>
#include <vector>

using namespace nodel::htable;

/////////////////////////////////////////////////////////////////////////////
// Application types, made storable by overloads found through ADL
/////////////////////////////////////////////////////////////////////////////
namespace app {

struct Point
{
    int32_t x, y;
    bool operator == (const Point&) const = default;
};

constexpr EntryType point_type = entry_type::user;
constexpr EntryType path_type  = entry_type::user + 1;

inline Entry to_entry(type_tag<Point>, const Point& p, std::string& buffer) {
    buffer.resize(8);
    std::memcpy(buffer.data(), &p.x, 4);
    std::memcpy(buffer.data() + 4, &p.y, 4);
    return {point_type, buffer};
}

inline Point from_entry(type_tag<Point>, const Entry& e) {
    if (e.type != point_type || e.data.size() != 8)
        throw EntryTypeError("Point", e.type);
    Point p;
    std::memcpy(&p.x, e.data.data(), 4);
    std::memcpy(&p.y, e.data.data() + 4, 4);
    return p;
}

// A standard library specialization of an application type, found through
// the namespace of its template argument.
inline Entry to_entry(type_tag<std::vector<Point>>, const std::vector<Point>& path, std::string& buffer) {
    buffer.clear();
    std::string point;
    for (auto& p : path)
        buffer += encode(p, point).data;
    return {path_type, buffer};
}

inline std::vector<Point> from_entry(type_tag<std::vector<Point>>, const Entry& e) {
    if (e.type != path_type || e.data.size() % 8 != 0)
        throw EntryTypeError("Path", e.type);
    std::vector<Point> path;
    for (size_t i = 0; i < e.data.size(); i += 8)
        path.push_back(decode<Point>({point_type, e.data.substr(i, 8)}));
    return path;
}

/// Encodable only.
struct Tag { std::string name; };
inline Entry to_entry(type_tag<Tag>, const Tag& t, std::string&) { return {entry_type::user + 2, t.name}; }

/// Not storable.
struct Opaque {};

} // namespace app

static_assert(Encodable<int> && Decodable<int>);
static_assert(Encodable<uint8_t> && Decodable<uint64_t>);
static_assert(Encodable<bool> && Encodable<double> && Encodable<float>);
static_assert(Encodable<std::string> && Encodable<std::string_view> && Decodable<std::string_view>);
static_assert(Encodable<std::nullptr_t> && Encodable<Entry> && Decodable<Entry>);
static_assert(!Encodable<char> && !Encodable<char32_t>);  // characters are not numbers
static_assert(!Encodable<long double> && !Encodable<void*> && !Encodable<const char*>);
static_assert(Encodable<app::Point> && Decodable<app::Point>);
static_assert(Encodable<std::vector<app::Point>> && Decodable<std::vector<app::Point>>);
static_assert(Encodable<app::Tag> && !Decodable<app::Tag>);
static_assert(!Encodable<app::Opaque> && !Decodable<app::Opaque>);
static_assert(!Encodable<std::vector<int>>);
static_assert(Encodable<nodel::Key> && Decodable<nodel::Key>);
static_assert(Encodable<nodel::Object> && Decodable<nodel::Object>);

namespace {

template <class T>
T round_trip(const T& value) {
    std::string buffer;
    return decode<T>(encode(value, buffer));
}

std::string bytes(std::initializer_list<int> list) {
    std::string s;
    for (auto c : list) s += (char)c;
    return s;
}

} // namespace

/////////////////////////////////////////////////////////////////////////////
// Built-in encodings
/////////////////////////////////////////////////////////////////////////////

TEST(Codec, Nil) {
    std::string buffer;
    auto e = encode(nullptr, buffer);
    EXPECT_EQ(e.type, entry_type::nil);
    EXPECT_TRUE(e.data.empty());
    EXPECT_EQ(decode<std::nullptr_t>(e), nullptr);
    EXPECT_THROW(decode<std::nullptr_t>({entry_type::nil, "x"}), EntryTypeError);
}

TEST(Codec, Bool) {
    std::string buffer;
    EXPECT_EQ(encode(true, buffer), (Entry{entry_type::boolean, bytes({1})}));
    EXPECT_EQ(encode(false, buffer), (Entry{entry_type::boolean, bytes({0})}));
    EXPECT_TRUE(round_trip(true));
    EXPECT_FALSE(round_trip(false));
    EXPECT_THROW(decode<bool>({entry_type::boolean, bytes({2})}), EntryTypeError);
    EXPECT_THROW(decode<bool>({entry_type::boolean, ""}), EntryTypeError);
    EXPECT_THROW(decode<bool>({entry_type::int64, bytes({1})}), EntryTypeError);
}

TEST(Codec, IntegerLayout) {
    std::string buffer;
    EXPECT_EQ(encode(int64_t{-1}, buffer), (Entry{entry_type::int64, std::string(8, '\xff')}));
    EXPECT_EQ(encode(uint64_t{0x0807060504030201}, buffer),
              (Entry{entry_type::uint64, bytes({1, 2, 3, 4, 5, 6, 7, 8})}));
    EXPECT_EQ(encode(int8_t{-2}, buffer).data, bytes({0xfe, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff}));
}

TEST(Codec, IntegerWidthsShareEncoding) {
    std::string a, b, c;
    EXPECT_EQ(encode(int8_t{42}, a), encode(int64_t{42}, b));
    EXPECT_EQ(encode(short{42}, a), encode(42L, b));
    EXPECT_EQ(encode(uint8_t{42}, a), encode(uint64_t{42}, b));
    EXPECT_NE(encode(42, a), encode(42u, c));  // signedness is part of the type
}

TEST(Codec, IntegerRoundTrip) {
    EXPECT_EQ(round_trip(int8_t{-128}), -128);
    EXPECT_EQ(round_trip(int16_t{-32768}), -32768);
    EXPECT_EQ(round_trip(std::numeric_limits<int64_t>::min()), std::numeric_limits<int64_t>::min());
    EXPECT_EQ(round_trip(std::numeric_limits<uint64_t>::max()), std::numeric_limits<uint64_t>::max());
    EXPECT_EQ(round_trip(0u), 0u);
}

TEST(Codec, IntegerCrossDecode) {
    std::string buffer;
    EXPECT_EQ(decode<uint32_t>(encode(int64_t{7}, buffer)), 7u);
    EXPECT_EQ(decode<int8_t>(encode(uint64_t{127}, buffer)), 127);
    EXPECT_EQ(decode<int64_t>(encode(uint32_t{0xffffffff}, buffer)), 0xffffffffll);
}

TEST(Codec, IntegerOutOfRange) {
    std::string buffer;
    EXPECT_THROW(decode<int8_t>(encode(128, buffer)), EntryTypeError);
    EXPECT_THROW(decode<uint32_t>(encode(-1, buffer)), EntryTypeError);
    EXPECT_THROW(decode<int64_t>(encode(std::numeric_limits<uint64_t>::max(), buffer)), EntryTypeError);
    EXPECT_THROW(decode<uint16_t>(encode(uint64_t{65536}, buffer)), EntryTypeError);
}

TEST(Codec, IntegerMalformed) {
    EXPECT_THROW(decode<int>({entry_type::int64, "1234567"}), EntryTypeError);
    EXPECT_THROW(decode<int>({entry_type::uint64, "123456789"}), EntryTypeError);
    EXPECT_THROW(decode<int>({entry_type::string, "12345678"}), EntryTypeError);
    EXPECT_THROW(decode<int>({entry_type::float64, "12345678"}), EntryTypeError);
}

TEST(Codec, Float) {
    std::string buffer;
    EXPECT_EQ(encode(1.0, buffer), (Entry{entry_type::float64, bytes({0, 0, 0, 0, 0, 0, 0xf0, 0x3f})}));
    std::string a, b;
    EXPECT_EQ(encode(1.5f, a), encode(1.5, b));  // float widens to double
    EXPECT_NE(encode(0.0, a), encode(-0.0, b));
    EXPECT_EQ(round_trip(3.25), 3.25);
    EXPECT_EQ(round_trip(-2.5f), -2.5f);
    EXPECT_EQ(round_trip(std::numeric_limits<double>::infinity()), std::numeric_limits<double>::infinity());
    EXPECT_TRUE(std::isnan(round_trip(std::numeric_limits<double>::quiet_NaN())));
    EXPECT_TRUE(std::signbit(round_trip(-0.0)));
    EXPECT_THROW(decode<double>(encode(1, buffer)), EntryTypeError);
    EXPECT_THROW(decode<double>({entry_type::float64, "1234"}), EntryTypeError);
}

TEST(Codec, String) {
    std::string buffer;
    std::string s{"he\0llo", 6};
    auto e = encode(s, buffer);
    EXPECT_EQ(e.type, entry_type::string);
    EXPECT_EQ(e.data.data(), s.data());  // not copied
    EXPECT_TRUE(buffer.empty());
    EXPECT_EQ(round_trip(s), s);
    EXPECT_EQ(round_trip(std::string{}), "");

    std::string_view sv{"view"};
    std::string other;
    EXPECT_EQ(encode(sv, buffer), encode(std::string{"view"}, other));  // same key
    EXPECT_EQ(decode<std::string_view>(encode(sv, buffer)).data(), sv.data());
    EXPECT_THROW(decode<std::string>(encode(1, buffer)), EntryTypeError);
    EXPECT_THROW(decode<std::string_view>({entry_type::user, "x"}), EntryTypeError);
}

TEST(Codec, EntryIsIdentity) {
    std::string buffer;
    Entry e{200, "raw"};
    EXPECT_EQ(encode(e, buffer), e);
    EXPECT_EQ(decode<Entry>(e), e);
}

TEST(Codec, DifferentTypesAreDifferentEncodings) {
    std::string a, b;
    EXPECT_NE(encode(1, a), encode(true, b));
    EXPECT_NE(encode(1, a), encode(1.0, b));
    EXPECT_NE(encode(std::string{}, a), encode(nullptr, b));
}

/////////////////////////////////////////////////////////////////////////////
// Application encodings
/////////////////////////////////////////////////////////////////////////////

TEST(Codec, UserType) {
    std::string buffer;
    app::Point p{3, -4};
    auto e = encode(p, buffer);
    EXPECT_EQ(e.type, app::point_type);
    EXPECT_EQ(e.data.size(), 8u);
    EXPECT_EQ(decode<app::Point>(e), p);
    EXPECT_THROW(decode<app::Point>(encode(1, buffer)), EntryTypeError);
}

TEST(Codec, UserTemplateSpecialization) {
    std::vector<app::Point> path{{1, 2}, {3, 4}, {5, 6}};
    EXPECT_EQ(round_trip(path), path);
    EXPECT_EQ(round_trip(std::vector<app::Point>{}), std::vector<app::Point>{});
}

/////////////////////////////////////////////////////////////////////////////
// HashMap
/////////////////////////////////////////////////////////////////////////////

class HashMapTest : public ::testing::Test
{
  protected:
    void SetUp() override {
        auto name = std::string{"nodel_test_codec_"} + ::testing::UnitTest::GetInstance()->current_test_info()->name();
        path = std::filesystem::temp_directory_path() / name;
        std::filesystem::remove(path);
        file.open(path);
    }

    void TearDown() override {
        file.close();
        std::filesystem::remove(path);
    }

    std::filesystem::path path;
    Pow2BlockFile file;
};

TEST_F(HashMapTest, StringToInt) {
    HashMap<std::string, int64_t> map{file, HashMap<std::string, int64_t>::create(file)};
    EXPECT_TRUE(map.empty());
    EXPECT_TRUE(map.put("one", 1));
    EXPECT_TRUE(map.put("two", 2));
    EXPECT_FALSE(map.put("one", 11));
    EXPECT_EQ(map.size(), 2u);
    EXPECT_EQ(map.get("one"), 11);
    EXPECT_EQ(map.get("two"), 2);
    EXPECT_EQ(map.get("three"), std::nullopt);
    EXPECT_TRUE(map.contains("two"));
    EXPECT_TRUE(map.remove("two"));
    EXPECT_FALSE(map.contains("two"));
    EXPECT_TRUE(map.remove("one"));
    EXPECT_TRUE(map.empty());
}

TEST_F(HashMapTest, IterationDecodes) {
    HashMap<int, std::string> map{file, HashMap<int, std::string>::create(file)};
    std::map<int, std::string> ref;
    for (int i = -500; i < 500; ++i) {
        map.put(i, std::to_string(i * 3));
        ref[i] = std::to_string(i * 3);
    }
    std::map<int, std::string> seen;
    for (auto [k, v] : map)
        EXPECT_TRUE(seen.emplace(k, v).second);
    EXPECT_EQ(seen, ref);
}

TEST_F(HashMapTest, UserTypes) {
    using Map = HashMap<app::Point, std::vector<app::Point>>;
    Map map{file, Map::create(file)};
    for (int32_t i = 0; i < 200; ++i) {
        std::vector<app::Point> path(i % 10, app::Point{i, -i});
        map.put({i, i * 2}, path);
    }
    EXPECT_EQ(map.size(), 200u);
    EXPECT_EQ(map.get({7, 14}), std::vector<app::Point>(7, app::Point{7, -7}));
    EXPECT_EQ(map.get({7, 15}), std::nullopt);
    for (auto [key, path] : map)
        EXPECT_EQ(path.size(), (size_t)(key.x % 10));
}

TEST_F(HashMapTest, PersistsAcrossReopen) {
    {
        auto root = HashMap<std::string, double>::create(file);
        file.set_root(root);
        HashMap<std::string, double> map{file, root};
        map.put("pi", 3.14159);
        map.put("e", 2.71828);
    }
    file.close();
    file.open(path);
    HashMap<std::string, double> map{file, file.root()};
    EXPECT_EQ(map.get("pi"), 3.14159);
    EXPECT_EQ(map.get("e"), 2.71828);
}

TEST_F(HashMapTest, WidthsShareKeys) {
    auto root = HashTable::create(file);
    HashMap<int32_t, std::string> narrow{file, root};
    HashMap<int64_t, std::string> wide{file, root};
    narrow.put(5, "five");
    EXPECT_EQ(wide.get(5), "five");
    EXPECT_FALSE(wide.put(5, "FIVE"));
    EXPECT_EQ(narrow.get(5), "FIVE");

    HashMap<uint32_t, std::string> unsigned_view{file, root};
    EXPECT_EQ(unsigned_view.get(5u), std::nullopt);  // a different key
}

TEST_F(HashMapTest, WrongValueTypeThrows) {
    auto root = HashTable::create(file);
    HashMap<std::string, std::string> strings{file, root};
    HashMap<std::string, int64_t> ints{file, root};
    strings.put("k", "not an integer");
    EXPECT_THROW(ints.get("k"), EntryTypeError);
    EXPECT_TRUE(ints.contains("k"));
}

TEST_F(HashMapTest, MixedKeyTypesInOneTable) {
    auto root = HashTable::create(file);
    HashMap<int64_t, std::string> by_int{file, root};
    HashMap<std::string, std::string> by_string{file, root};
    HashMap<bool, std::string> by_bool{file, root};
    by_int.put(1, "int");
    by_string.put(std::string(8, '\0'), "string");  // same bytes as the integer 0, different type
    by_bool.put(true, "bool");
    EXPECT_EQ(by_int.size(), 3u);
    EXPECT_EQ(by_int.get(1), "int");
    EXPECT_EQ(by_bool.get(true), "bool");
    EXPECT_EQ(by_int.get(0), std::nullopt);
}

TEST_F(HashMapTest, StringViewValuesReferToFile) {
    HashMap<std::string_view, std::string_view> map{file, HashMap<std::string_view, std::string_view>::create(file)};
    map.put("key", "value");
    auto v = map.get("key");
    ASSERT_TRUE(v.has_value());
    EXPECT_EQ(*v, "value");
    EXPECT_TRUE(file.contains(v->data()));
    // putting a view into the file is safe, even when the file grows
    for (int i = 0; i < 2000; ++i)
        map.put(std::to_string(i), *map.get("key"));
    EXPECT_EQ(map.get("1999"), "value");
}

TEST_F(HashMapTest, RawEntries) {
    HashMap<Entry, Entry> map{file, HashMap<Entry, Entry>::create(file)};
    map.put({200, "k"}, {201, "v"});
    EXPECT_EQ(map.get({200, "k"})->type, 201);
    HashMap<int, int> ints{file, map.root()};
    ints.put(1, 2);
    EXPECT_EQ(map.size(), 2u);
}

/////////////////////////////////////////////////////////////////////////////
// nodel::Key
/////////////////////////////////////////////////////////////////////////////

using nodel::Key;
using nodel::Object;
using nodel::Int;
using nodel::UInt;
using nodel::Float;
using nodel::operator""_key;

TEST(KeyCodec, Scalars) {
    std::string buffer;
    EXPECT_EQ(encode(Key{}, buffer).type, entry_type::nil);
    EXPECT_EQ(round_trip(Key{}), nodel::nil);
    EXPECT_EQ(round_trip(Key{-7}).type(), Key::INT);
    EXPECT_EQ(round_trip(Key{-7}), -7);
    EXPECT_EQ(round_trip(Key{2.5}).type(), Key::FLOAT);
    EXPECT_EQ(round_trip(Key{2.5}), 2.5);
    EXPECT_EQ(round_trip(Key{"abc"}), "abc");
    EXPECT_EQ(round_trip(Key{std::string("a\0b", 3)}).as<std::string_view>(), std::string_view("a\0b", 3));
}

TEST(KeyCodec, EqualKeysShareEncoding) {
    std::string a, b;
    EXPECT_EQ(encode(Key{true}, a), encode(Key{1}, b));
    EXPECT_EQ(encode(Key{false}, a), encode(Key{0}, b));
    EXPECT_EQ(encode(Key{UInt{5}}, a), encode(Key{5}, b));
    EXPECT_EQ(encode(Key{5.0}, a), encode(Key{5}, b));
    EXPECT_EQ(encode(Key{-0.0}, a), encode(Key{0}, b));
    EXPECT_EQ(encode(Key{-9223372036854775808.0}, a), encode(Key{std::numeric_limits<Int>::min()}, b));
    EXPECT_EQ(encode(Key{9223372036854775808.0}, a), encode(Key{UInt{1} << 63}, b));
    EXPECT_EQ(encode(Key{std::numeric_limits<Float>::quiet_NaN()}, a), encode(Key{-std::numeric_limits<Float>::quiet_NaN()}, b));
    EXPECT_NE(encode(Key{5.5}, a), encode(Key{5}, b));
    EXPECT_NE(encode(Key{"1"}, a), encode(Key{1}, b));
}

TEST(KeyCodec, CanonicalTypes) {
    EXPECT_EQ(round_trip(Key{true}).type(), Key::INT);
    EXPECT_EQ(round_trip(Key{3.0}).type(), Key::INT);
    EXPECT_EQ(round_trip(Key{UInt{3}}).type(), Key::INT);
    auto big = Key{std::numeric_limits<UInt>::max()};
    EXPECT_EQ(round_trip(big).type(), Key::UINT);
    EXPECT_EQ(round_trip(big), std::numeric_limits<UInt>::max());
    auto inf = Key{std::numeric_limits<Float>::infinity()};
    EXPECT_EQ(round_trip(inf).type(), Key::FLOAT);
    EXPECT_EQ(round_trip(inf), std::numeric_limits<Float>::infinity());
    auto huge = Key{1e30};
    EXPECT_EQ(round_trip(huge).type(), Key::FLOAT);
    EXPECT_TRUE(std::isnan(round_trip(Key{std::nan("")}).as<Float>()));
}

TEST(KeyCodec, DecodesBuiltInTypes) {
    std::string buffer;
    EXPECT_EQ(decode<Key>(encode(true, buffer)), true);
    EXPECT_EQ(decode<Key>(encode(true, buffer)).type(), Key::BOOL);
    EXPECT_EQ(decode<Key>(encode(uint64_t{9}, buffer)).type(), Key::UINT);
    EXPECT_EQ(decode<Key>(encode(4.0, buffer)).type(), Key::FLOAT);
    EXPECT_EQ(decode<Key>(encode(std::string{"s"}, buffer)), "s");
    EXPECT_THROW(decode<Key>({entry_type::list, ""}), EntryTypeError);
    EXPECT_THROW(decode<Key>({entry_type::user, ""}), EntryTypeError);
}

/////////////////////////////////////////////////////////////////////////////
// nodel::Object
/////////////////////////////////////////////////////////////////////////////

TEST(ObjectCodec, Scalars) {
    std::string buffer;
    EXPECT_EQ(round_trip(Object{nodel::nil}), nodel::nil);
    EXPECT_EQ(round_trip(Object{true}).type(), Object::BOOL);
    EXPECT_EQ(round_trip(Object{-3}).type(), Object::INT);
    EXPECT_EQ(round_trip(Object{UInt{3}}).type(), Object::UINT);
    EXPECT_EQ(round_trip(Object{3.0}).type(), Object::FLOAT);
    EXPECT_EQ(round_trip(Object{"text"}), "text");
    EXPECT_EQ(encode(Object{42}, buffer), (Entry{entry_type::int64, bytes({42, 0, 0, 0, 0, 0, 0, 0})}));
    EXPECT_EQ(encode(Object{"s"}, buffer), (Entry{entry_type::string, "s"}));
}

TEST(ObjectCodec, Containers) {
    auto obj = nodel::json::parse(R"({"a": [1, -2, 3.5, true, null, "x", [], {}], "b": {"c": {"d": [[1], [2]]}}, "e": ""})");
    ASSERT_EQ(obj.type(), Object::OMAP);
    auto copy = round_trip(obj);
    EXPECT_EQ(copy.type(), Object::OMAP);
    EXPECT_EQ(copy.to_json(), obj.to_json());
    EXPECT_TRUE(copy.parent().is_nil());
    EXPECT_EQ(copy.get("a"_key).type(), Object::LIST);
    EXPECT_EQ(copy.get("a"_key).get(3).type(), Object::BOOL);
    EXPECT_EQ(copy.get("a"_key).get(1).type(), Object::INT);
    EXPECT_EQ(copy.get("a"_key).get(7).type(), Object::OMAP);
}

TEST(ObjectCodec, MapKeysKeepTheirTypes) {
    Object smap = Object::SMAP;
    smap.set(Key{1}, "int");
    smap.set(Key{UInt{2}}, "uint");
    smap.set(Key{2.5}, "float");
    smap.set(Key{"s"}, "str");
    smap.set(Key{}, "nil");
    auto copy = round_trip(smap);
    ASSERT_EQ(copy.type(), Object::SMAP);
    EXPECT_EQ(copy.size(), 5u);
    std::vector<Key::ReprIX> types;
    for (auto& key : copy.iter_keys()) types.push_back(key.type());
    EXPECT_EQ(types, (std::vector<Key::ReprIX>{Key::NIL, Key::INT, Key::UINT, Key::FLOAT, Key::STR}));
    EXPECT_EQ(copy.get(Key{2.5}), "float");
}

TEST(ObjectCodec, OrderedMapKeepsOrder) {
    Object omap = Object::OMAP;
    for (int i = 20; i > 0; --i) omap.set(Key{i}, i * i);
    auto copy = round_trip(omap);
    ASSERT_EQ(copy.type(), Object::OMAP);
    std::vector<Int> keys;
    for (auto& key : copy.iter_keys()) keys.push_back(key.as<Int>());
    std::vector<Int> expect;
    for (int i = 20; i > 0; --i) expect.push_back(i);
    EXPECT_EQ(keys, expect);
}

TEST(ObjectCodec, LongStrings) {
    Object list = Object::LIST;
    list.append(std::string(300, 'x'));
    list.append(std::string(70000, 'y'));
    auto copy = round_trip(list);
    EXPECT_EQ(copy.get(0).as<std::string>().size(), 300u);
    EXPECT_EQ(copy.get(1).as<std::string>(), std::string(70000, 'y'));
}

TEST(ObjectCodec, Errors) {
    std::string buffer;
    EXPECT_THROW(encode(Object{}, buffer), nodel::EmptyReference);

    EXPECT_THROW(decode<Object>({entry_type::user, ""}), EntryTypeError);
    EXPECT_THROW(decode<Object>({entry_type::list, ""}), EntryTypeError);              // no count
    EXPECT_THROW(decode<Object>({entry_type::list, bytes({2, 0})}), EntryTypeError);   // short
    EXPECT_THROW(decode<Object>({entry_type::list, bytes({0, 0})}), EntryTypeError);   // trailing data
    EXPECT_THROW(decode<Object>({entry_type::list, bytes({1, 99})}), EntryTypeError);  // bad element type
    EXPECT_THROW(decode<Object>({entry_type::list, bytes({1, 1, 2})}), EntryTypeError);  // bad bool
    EXPECT_THROW(decode<Object>({entry_type::list, bytes({1, 5, 5, 'a'})}), EntryTypeError);  // short string
    EXPECT_THROW(decode<Object>({entry_type::sorted_map, bytes({1, 6, 0, 0})}), EntryTypeError);  // list key
    EXPECT_THROW(decode<Object>({entry_type::list, std::string(11, '\xff')}), EntryTypeError);  // varint overflow
    EXPECT_EQ(decode<Object>({entry_type::list, bytes({0})}).size(), 0u);
}

TEST_F(HashMapTest, KeyToObject) {
    using Map = HashMap<Key, Object>;
    Map map{file, Map::create(file)};
    EXPECT_TRUE(map.put(Key{1}, nodel::json::parse("[1, 2, 3]")));
    EXPECT_FALSE(map.put(Key{1.0}, nodel::json::parse(R"({"x": 1})")));  // same key
    EXPECT_FALSE(map.put(Key{true}, "replaced"));
    EXPECT_TRUE(map.put(Key{"1"}, 1.5));
    EXPECT_EQ(map.size(), 2u);
    EXPECT_EQ(map.get(Key{UInt{1}}), "replaced");
    EXPECT_EQ(map.get(Key{"1"}), 1.5);

    for (int i = 0; i < 1000; ++i)
        map.put(Key{std::to_string(i)}, nodel::json::parse("{\"i\": " + std::to_string(i) + "}"));
    EXPECT_EQ(map.get(Key{"777"})->get("i"_key), 777);

    HashMap<int64_t, std::string> ints{file, map.root()};
    EXPECT_EQ(ints.get(1), "replaced");
}
