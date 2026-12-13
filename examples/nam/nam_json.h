// Minimal JSON reader for .nam files (no dependencies, no exceptions escape
// parse(): it returns false and a message instead).
//
// A .nam file is one JSON object; its "weights" array can hold 100k+ numbers,
// so numbers are parsed with strtod straight into a vector<double> when the
// array is all numbers (the common case) rather than one heap node each.
#pragma once
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace nam {

struct Json {
    enum Type { Null, Bool, Num, Str, Arr, Obj, NumArr } type = Null;
    bool b = false;
    double n = 0;
    std::string s;
    std::vector<Json> a;                    // Arr
    std::vector<double> na;                 // NumArr: an array that holds only numbers
    std::map<std::string, Json> o;          // Obj

    bool isNull() const { return type == Null; }
    bool isObj() const { return type == Obj; }
    bool isStr() const { return type == Str; }
    bool isNum() const { return type == Num; }
    bool isArr() const { return type == Arr || type == NumArr; }
    bool has(const char* k) const { return type == Obj && o.count(k) > 0; }
    const Json& operator[](const char* k) const {
        static const Json none;
        if (type != Obj) return none;
        auto it = o.find(k);
        return it == o.end() ? none : it->second;
    }
    size_t size() const { return type == NumArr ? na.size() : a.size(); }
    // Element i of an array (a NumArr element is made on the fly).
    Json at(size_t i) const {
        if (type == NumArr) { Json j; j.type = Num; j.n = na[i]; return j; }
        return a[i];
    }
    double num(double def = 0) const { return type == Num ? n : (type == Bool ? (b ? 1 : 0) : def); }
    int integer(int def = 0) const { return type == Num ? (int)std::lround(n) : def; }
    bool boolean(bool def = false) const { return type == Bool ? b : (type == Num ? n != 0 : def); }
    std::string str(const std::string& def = "") const { return type == Str ? s : def; }
    std::vector<double> numbers() const {
        if (type == NumArr) return na;
        std::vector<double> r;
        if (type == Arr) for (auto& e : a) r.push_back(e.num());
        return r;
    }
};

class JsonParser {
public:
    static bool parse(const char* text, size_t len, Json& out, std::string& err) {
        JsonParser p{ text, text + len, "" };
        p.ws();
        if (!p.value(out, 0)) { err = p.err.empty() ? "bad JSON" : p.err; return false; }
        p.ws();
        if (p.c != p.e) { err = "trailing data after JSON"; return false; }
        return true;
    }
private:
    const char* c; const char* e; std::string err;
    JsonParser(const char* b, const char* en, const char*) : c(b), e(en) {}
    void ws() { while (c < e && (*c == ' ' || *c == '\n' || *c == '\r' || *c == '\t')) ++c; }
    bool fail(const char* m) { if (err.empty()) err = m; return false; }
    bool lit(const char* w) { const size_t n = std::strlen(w); if ((size_t)(e - c) >= n && !std::strncmp(c, w, n)) { c += n; return true; } return false; }

    bool value(Json& j, int depth) {
        if (depth > 64) return fail("JSON nested too deeply");
        if (c >= e) return fail("unexpected end of JSON");
        switch (*c) {
            case '{': return object(j, depth);
            case '[': return array(j, depth);
            case '"': j.type = Json::Str; return string(j.s);
            case 't': if (lit("true")) { j.type = Json::Bool; j.b = true; return true; } return fail("bad literal");
            case 'f': if (lit("false")) { j.type = Json::Bool; j.b = false; return true; } return fail("bad literal");
            case 'n': if (lit("null")) { j.type = Json::Null; return true; } return fail("bad literal");
            case 'N': if (lit("NaN")) { j.type = Json::Num; j.n = std::nan(""); return true; } return fail("bad literal");
            case 'I': if (lit("Infinity")) { j.type = Json::Num; j.n = INFINITY; return true; } return fail("bad literal");
            default:  return number(j);
        }
    }
    bool number(Json& j) {
        if (*c == '-' && c + 1 < e && c[1] == 'I') { c += 1; if (lit("Infinity")) { j.type = Json::Num; j.n = -INFINITY; return true; } return fail("bad number"); }
        // strtod needs a terminated string: numbers are short, copy to a small buffer.
        char buf[64]; size_t n = 0;
        while (c + n < e && n < sizeof buf - 1 && (std::strchr("+-0123456789.eE", c[n]))) { buf[n] = c[n]; ++n; }
        if (n == 0) return fail("unexpected character in JSON");
        buf[n] = 0;
        char* endp = nullptr; const double v = std::strtod(buf, &endp);
        if (endp == buf) return fail("bad number");
        c += (endp - buf);
        j.type = Json::Num; j.n = v; return true;
    }
    bool string(std::string& s) {
        ++c; s.clear();
        while (c < e && *c != '"') {
            if (*c == '\\') {
                if (++c >= e) return fail("bad escape");
                switch (*c) {
                    case 'n': s += '\n'; break; case 't': s += '\t'; break; case 'r': s += '\r'; break;
                    case 'b': s += '\b'; break; case 'f': s += '\f'; break;
                    case 'u': {
                        if (e - c < 5) return fail("bad \\u escape");
                        unsigned cp = (unsigned)std::strtoul(std::string(c + 1, 4).c_str(), nullptr, 16); c += 4;
                        if (cp < 0x80) s += (char)cp;
                        else if (cp < 0x800) { s += (char)(0xC0 | (cp >> 6)); s += (char)(0x80 | (cp & 0x3F)); }
                        else { s += (char)(0xE0 | (cp >> 12)); s += (char)(0x80 | ((cp >> 6) & 0x3F)); s += (char)(0x80 | (cp & 0x3F)); }
                        break;
                    }
                    default: s += *c;
                }
                ++c;
            } else s += *c++;
        }
        if (c >= e) return fail("unterminated string");
        ++c; return true;
    }
    bool array(Json& j, int depth) {
        ++c; ws();
        j.type = Json::NumArr;                  // until a non-number shows up
        if (c < e && *c == ']') { ++c; return true; }
        for (;;) {
            ws();
            if (j.type == Json::NumArr && c < e && (*c == '-' || (*c >= '0' && *c <= '9'))) {
                Json t; if (!number(t)) return false;
                j.na.push_back(t.n);
            } else {
                if (j.type == Json::NumArr) {   // convert what we have to generic nodes
                    j.type = Json::Arr; j.a.reserve(j.na.size() + 1);
                    for (double d : j.na) { Json t; t.type = Json::Num; t.n = d; j.a.push_back(std::move(t)); }
                    j.na.clear(); j.na.shrink_to_fit();
                }
                Json v; if (!value(v, depth + 1)) return false;
                j.a.push_back(std::move(v));
            }
            ws();
            if (c < e && *c == ',') { ++c; continue; }
            if (c < e && *c == ']') { ++c; return true; }
            return fail("expected , or ] in array");
        }
    }
    bool object(Json& j, int depth) {
        ++c; ws(); j.type = Json::Obj;
        if (c < e && *c == '}') { ++c; return true; }
        for (;;) {
            ws();
            if (c >= e || *c != '"') return fail("expected string key");
            std::string k; if (!string(k)) return false;
            ws(); if (c >= e || *c != ':') return fail("expected :"); ++c; ws();
            Json v; if (!value(v, depth + 1)) return false;
            j.o[k] = std::move(v);
            ws();
            if (c < e && *c == ',') { ++c; continue; }
            if (c < e && *c == '}') { ++c; return true; }
            return fail("expected , or } in object");
        }
    }
};

} // namespace nam
