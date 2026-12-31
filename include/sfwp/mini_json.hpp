#pragma once
// Zero-dependency bounded C++17 JSON DOM for Waves API3 JSON-RPC 2.0 (`rpc.inc`).
// Replaces 22,271-line third-party `vendor/json.hpp`.
#include <charconv>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace sfwp {

class MiniJson {
public:
    enum class Kind : uint8_t { Invalid, Null, Bool, Int, UInt, Double, String, Array, Object };
    struct exception {};

    MiniJson() noexcept : kind_(Kind::Null) {}
    MiniJson(std::nullptr_t) noexcept : kind_(Kind::Null) {}
    MiniJson(bool b) noexcept : kind_(Kind::Bool), b_(b) {}
    MiniJson(int v) noexcept : kind_(Kind::Int), i_(v) {}
    MiniJson(long v) noexcept : kind_(Kind::Int), i_(v) {}
    MiniJson(long long v) noexcept : kind_(Kind::Int), i_(v) {}
    MiniJson(unsigned v) noexcept : kind_(Kind::UInt), u_(v) {}
    MiniJson(unsigned long v) noexcept : kind_(Kind::UInt), u_(v) {}
    MiniJson(unsigned long long v) noexcept : kind_(Kind::UInt), u_(v) {}
    MiniJson(double v) noexcept : kind_(Kind::Double), d_(v) {}
    MiniJson(const char *s) : kind_(Kind::String), str_(s ? s : "") {}
    MiniJson(std::string s) noexcept : kind_(Kind::String), str_(std::move(s)) {}
    MiniJson(std::string_view s) : kind_(Kind::String), str_(s) {}

    static MiniJson invalid() noexcept { MiniJson j; j.kind_ = Kind::Invalid; return j; }
    static MiniJson array(std::initializer_list<const char *> items = {}) {
        MiniJson j; j.kind_ = Kind::Array;
        j.arr_.reserve(items.size());
        for (const char *s : items) j.arr_.emplace_back(s);
        return j;
    }
    static MiniJson object(std::initializer_list<std::pair<const char *, MiniJson>> items = {}) {
        MiniJson j; j.kind_ = Kind::Object;
        for (const auto &kv : items) j[kv.first] = kv.second;
        return j;
    }

    bool is_discarded() const noexcept { return kind_ == Kind::Invalid; }
    bool is_null() const noexcept { return kind_ == Kind::Null; }
    bool is_boolean() const noexcept { return kind_ == Kind::Bool; }
    bool is_string() const noexcept { return kind_ == Kind::String; }
    bool is_array() const noexcept { return kind_ == Kind::Array; }
    bool is_object() const noexcept { return kind_ == Kind::Object; }
    bool is_number_integer() const noexcept { return kind_ == Kind::Int || kind_ == Kind::UInt; }
    bool is_number_unsigned() const noexcept { return kind_ == Kind::UInt; }
    bool is_number() const noexcept { return is_number_integer() || kind_ == Kind::Double; }

    size_t size() const noexcept {
        return kind_ == Kind::Array ? arr_.size() : (kind_ == Kind::Object ? obj_.size() : 0u);
    }
    bool empty() const noexcept { return size() == 0u; }

    bool contains(std::string_view k) const noexcept {
        if (kind_ != Kind::Object) return false;
        for (const auto &kv : obj_) if (kv.first == k) return true;
        return false;
    }

    const MiniJson &at(std::string_view k) const {
        if (kind_ != Kind::Object) throw exception{};
        for (const auto &kv : obj_) if (kv.first == k) return kv.second;
        throw exception{};
    }

    MiniJson &operator[](std::string_view k) {
        if (kind_ == Kind::Null) kind_ = Kind::Object;
        if (kind_ != Kind::Object) throw exception{};
        for (auto &kv : obj_) if (kv.first == k) return kv.second;
        obj_.emplace_back(std::string(k), MiniJson{});
        return obj_.back().second;
    }

    void erase(std::string_view k) noexcept {
        if (kind_ != Kind::Object) return;
        for (auto it = obj_.begin(); it != obj_.end(); ++it) {
            if (it->first == k) { obj_.erase(it); return; }
        }
    }

    void push_back(MiniJson v) {
        if (kind_ == Kind::Null) kind_ = Kind::Array;
        if (kind_ != Kind::Array) throw exception{};
        arr_.push_back(std::move(v));
    }

    template <typename T>
    T get() const {
        if constexpr (std::is_same_v<T, std::string>) {
            if (kind_ != Kind::String) throw exception{};
            return str_;
        } else if constexpr (std::is_same_v<T, bool>) {
            if (kind_ != Kind::Bool) throw exception{};
            return b_;
        } else if constexpr (std::is_same_v<T, int64_t>) {
            if (kind_ == Kind::Int) return i_;
            if (kind_ == Kind::UInt && u_ <= uint64_t(INT64_MAX)) return int64_t(u_);
            throw exception{};
        } else if constexpr (std::is_same_v<T, uint64_t>) {
            if (kind_ == Kind::UInt) return u_;
            if (kind_ == Kind::Int && i_ >= 0) return uint64_t(i_);
            throw exception{};
        } else if constexpr (std::is_same_v<T, double>) {
            double v = kind_ == Kind::Double ? d_ : kind_ == Kind::Int ? double(i_) : kind_ == Kind::UInt ? double(u_) : NAN;
            if (!is_number() || !std::isfinite(v)) throw exception{};
            return v;
        } else {
            static_assert(!sizeof(T *), "Unsupported MiniJson::get<T>");
        }
    }

    template <typename Ref>
    const std::string &get_ref() const {
        static_assert(std::is_same_v<Ref, const std::string &>);
        if (kind_ != Kind::String) throw exception{};
        return str_;
    }

    std::string value(std::string_view k, const char *def) const {
        return contains(k) ? at(k).get<std::string>() : std::string(def ? def : "");
    }
    bool value(std::string_view k, bool def) const {
        return contains(k) ? at(k).get<bool>() : def;
    }
    MiniJson value(std::string_view k, MiniJson def) const {
        return contains(k) ? at(k) : std::move(def);
    }

    bool operator==(std::string_view s) const noexcept { return kind_ == Kind::String && str_ == s; }
    bool operator!=(std::string_view s) const noexcept { return !(*this == s); }

    std::string dump() const {
        std::string out;
        dumpTo(out);
        return out;
    }

    static MiniJson parse(const char *first, const char *last, int maxDepth = 8) noexcept try {
        if (!first || !last || first >= last) return invalid();
        for (const char *q = first; q < last; ++q) if (*q == '\0') return invalid();
        Parser p{first, last, maxDepth};
        MiniJson root = p.parseValue(0);
        p.skipWs();
        return (!root.is_discarded() && p.cur == p.end) ? std::move(root) : invalid();
    } catch (...) {
        return invalid();
    }

private:
    Kind kind_ = Kind::Null;
    bool b_ = false;
    int64_t i_ = 0;
    uint64_t u_ = 0;
    double d_ = 0.0;
    std::string str_;
    std::vector<MiniJson> arr_;
    std::vector<std::pair<std::string, MiniJson>> obj_;

    static void appendEscaped(std::string &out, std::string_view s) {
        out.push_back('"');
        for (unsigned char c : s) {
            switch (c) {
                case '"': out += "\\\""; break;
                case '\\': out += "\\\\"; break;
                case '\b': out += "\\b"; break;
                case '\f': out += "\\f"; break;
                case '\n': out += "\\n"; break;
                case '\r': out += "\\r"; break;
                case '\t': out += "\\t"; break;
                default:
                    if (c < 0x20u) {
                        char hex[7];
                        std::snprintf(hex, sizeof(hex), "\\u%04x", unsigned(c));
                        out += hex;
                    } else {
                        out.push_back(char(c));
                    }
                    break;
            }
        }
        out.push_back('"');
    }

    void dumpTo(std::string &out) const {
        char num[64];
        switch (kind_) {
            case Kind::Invalid:
            case Kind::Null: out += "null"; break;
            case Kind::Bool: out += (b_ ? "true" : "false"); break;
            case Kind::Int:
            case Kind::UInt:
            case Kind::Double: {
                if (kind_ == Kind::Double && !std::isfinite(d_)) { out += "null"; break; }
                auto end = num + sizeof(num);
                auto r = kind_ == Kind::Int ? std::to_chars(num, end, i_)
                       : kind_ == Kind::UInt ? std::to_chars(num, end, u_)
                       : std::to_chars(num, end, d_, std::chars_format::general, 17);
                out.append(num, r.ptr);
                break;
            }
            case Kind::String: appendEscaped(out, str_); break;
            case Kind::Array:
                out.push_back('[');
                for (size_t idx = 0; idx < arr_.size(); ++idx) {
                    if (idx) out.push_back(',');
                    arr_[idx].dumpTo(out);
                }
                out.push_back(']');
                break;
            case Kind::Object:
                out.push_back('{');
                for (size_t idx = 0; idx < obj_.size(); ++idx) {
                    if (idx) out.push_back(',');
                    appendEscaped(out, obj_[idx].first);
                    out.push_back(':');
                    obj_[idx].second.dumpTo(out);
                }
                out.push_back('}');
                break;
        }
    }

    struct Parser {
        const char *cur;
        const char *end;
        int maxDepth;

        void skipWs() noexcept {
            while (cur < end && (*cur == ' ' || *cur == '\t' || *cur == '\r' || *cur == '\n')) ++cur;
        }

        bool parseHex4(uint32_t &cp) noexcept {
            if (end - cur < 4) return false;
            cp = 0;
            for (int k = 0; k < 4; ++k) {
                char c = *cur++;
                uint32_t v = (c >= '0' && c <= '9') ? uint32_t(c - '0')
                           : (c >= 'a' && c <= 'f') ? uint32_t(10 + c - 'a')
                           : (c >= 'A' && c <= 'F') ? uint32_t(10 + c - 'A') : 16u;
                if (v > 15u) return false;
                cp = (cp << 4) | v;
            }
            return true;
        }

        static void appendUtf8(std::string &s, uint32_t cp) {
            if (cp <= 0x7Fu) s.push_back(char(cp));
            else if (cp <= 0x7FFu) {
                s.push_back(char(0xC0u | (cp >> 6)));
                s.push_back(char(0x80u | (cp & 0x3Fu)));
            } else if (cp <= 0xFFFFu) {
                s.push_back(char(0xE0u | (cp >> 12)));
                s.push_back(char(0x80u | ((cp >> 6) & 0x3Fu)));
                s.push_back(char(0x80u | (cp & 0x3Fu)));
            } else {
                s.push_back(char(0xF0u | (cp >> 18)));
                s.push_back(char(0x80u | ((cp >> 12) & 0x3Fu)));
                s.push_back(char(0x80u | ((cp >> 6) & 0x3Fu)));
                s.push_back(char(0x80u | (cp & 0x3Fu)));
            }
        }

        bool parseString(std::string &out) {
            if (cur >= end || *cur != '"') return false;
            ++cur;
            out.clear();
            while (cur < end) {
                unsigned char c = static_cast<unsigned char>(*cur++);
                if (c == '"') return true;
                if (c < 0x20u) return false;
                if (c != '\\') { out.push_back(char(c)); continue; }
                if (cur >= end) return false;
                char e = *cur++;
                switch (e) {
                    case '"': case '\\': case '/': out.push_back(e); break;
                    case 'b': out.push_back('\b'); break;
                    case 'f': out.push_back('\f'); break;
                    case 'n': out.push_back('\n'); break;
                    case 'r': out.push_back('\r'); break;
                    case 't': out.push_back('\t'); break;
                    case 'u': {
                        uint32_t cp = 0;
                        if (!parseHex4(cp)) return false;
                        if (cp >= 0xD800u && cp <= 0xDBFFu) {
                            if (end - cur < 2 || cur[0] != '\\' || cur[1] != 'u') return false;
                            cur += 2;
                            uint32_t lo = 0;
                            if (!parseHex4(lo) || lo < 0xDC00u || lo > 0xDFFFu) return false;
                            cp = 0x10000u + (((cp - 0xD800u) << 10) | (lo - 0xDC00u));
                        } else if (cp >= 0xDC00u && cp <= 0xDFFFu) {
                            return false;
                        }
                        appendUtf8(out, cp);
                        break;
                    }
                    default: return false;
                }
            }
            return false;
        }

        MiniJson parseNumber() noexcept {
            const char *start = cur;
            bool neg = false;
            if (cur < end && *cur == '-') { neg = true; ++cur; }
            if (cur >= end || *cur < '0' || *cur > '9') return invalid();
            if (*cur == '0') {
                ++cur;
                if (cur < end && *cur >= '0' && *cur <= '9') return invalid();
            } else {
                while (cur < end && *cur >= '0' && *cur <= '9') ++cur;
            }
            bool isFloat = false;
            if (cur < end && *cur == '.') {
                isFloat = true;
                ++cur;
                if (cur >= end || *cur < '0' || *cur > '9') return invalid();
                while (cur < end && *cur >= '0' && *cur <= '9') ++cur;
            }
            if (cur < end && (*cur == 'e' || *cur == 'E')) {
                isFloat = true;
                ++cur;
                if (cur < end && (*cur == '+' || *cur == '-')) ++cur;
                if (cur >= end || *cur < '0' || *cur > '9') return invalid();
                while (cur < end && *cur >= '0' && *cur <= '9') ++cur;
            }
            if (cur - start >= 128) return invalid();
            auto convert = [&](auto value) {
                auto r = std::from_chars(start, cur, value);
                return r.ec == std::errc() && r.ptr == cur ? MiniJson(value) : invalid();
            };
            if (isFloat) return convert(0.0);
            return neg ? convert(int64_t{}) : convert(uint64_t{});
        }

        MiniJson parseValue(int depth) {
            if (depth > maxDepth) return invalid();
            skipWs();
            if (cur >= end) return invalid();
            char c = *cur;
            if (c == 'n') {
                if (end - cur >= 4 && std::memcmp(cur, "null", 4) == 0) { cur += 4; return MiniJson(nullptr); }
                return invalid();
            }
            if (c == 't') {
                if (end - cur >= 4 && std::memcmp(cur, "true", 4) == 0) { cur += 4; return MiniJson(true); }
                return invalid();
            }
            if (c == 'f') {
                if (end - cur >= 5 && std::memcmp(cur, "false", 5) == 0) { cur += 5; return MiniJson(false); }
                return invalid();
            }
            if (c == '"') {
                std::string s;
                return parseString(s) ? MiniJson(std::move(s)) : invalid();
            }
            if (c == '[' || c == '{') {
                if (depth + 1 > maxDepth) return invalid();
                const bool isArr = (c == '[');
                ++cur;
                skipWs();
                MiniJson out = isArr ? MiniJson::array() : MiniJson::object();
                char closeCh = isArr ? ']' : '}';
                if (cur < end && *cur == closeCh) { ++cur; return out; }
                while (cur < end) {
                    if (isArr) {
                        MiniJson elem = parseValue(depth + 1);
                        if (elem.is_discarded()) return invalid();
                        out.arr_.push_back(std::move(elem));
                    } else {
                        std::string k;
                        if (!parseString(k)) return invalid();
                        skipWs();
                        if (cur >= end || *cur != ':') return invalid();
                        ++cur;
                        MiniJson val = parseValue(depth + 1);
                        if (val.is_discarded()) return invalid();
                        out[k] = std::move(val);
                    }
                    skipWs();
                    if (cur < end && *cur == closeCh) { ++cur; return out; }
                    if (cur >= end || *cur != ',') return invalid();
                    ++cur;
                    skipWs();
                }
                return invalid();
            }
            if (c == '-' || (c >= '0' && c <= '9')) return parseNumber();
            return invalid();
        }
    };
};

} // namespace sfwp
