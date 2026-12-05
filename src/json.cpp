// json.cpp — 迷你 JSON 解析（见 json.h）。
#include "json.h"
#include <cstdio>
#include <cstring>
#include <cstdlib>

namespace {

struct Parser {
    const char* start = nullptr;
    const char* p = nullptr;
    char* err = nullptr;
    int errcap = 0;

    bool fail(const char* msg) {
        if (err && errcap) _snprintf_s(err, (size_t)errcap, _TRUNCATE, "%s at offset %d", msg, (int)(p - start));
        return false;
    }
    void ws() { while (*p && ((unsigned char)*p == ' ' || (unsigned char)*p == '\t' || (unsigned char)*p == '\r' || (unsigned char)*p == '\n')) ++p; }

    static int hex4(const char* s) {
        int v = 0;
        for (int i = 0; i < 4; i++) {
            char c = s[i];
            v <<= 4;
            if (c >= '0' && c <= '9') v += c - '0';
            else if (c >= 'a' && c <= 'f') v += c - 'a' + 10;
            else if (c >= 'A' && c <= 'F') v += c - 'A' + 10;
            else return -1;
        }
        return v;
    }
    static void append_utf8(std::string& out, unsigned cp) {
        if (cp < 0x80) out += (char)cp;
        else if (cp < 0x800) {
            out += (char)(0xC0 | (cp >> 6));
            out += (char)(0x80 | (cp & 0x3F));
        } else if (cp < 0x10000) {
            out += (char)(0xE0 | (cp >> 12));
            out += (char)(0x80 | ((cp >> 6) & 0x3F));
            out += (char)(0x80 | (cp & 0x3F));
        } else {
            out += (char)(0xF0 | (cp >> 18));
            out += (char)(0x80 | ((cp >> 12) & 0x3F));
            out += (char)(0x80 | ((cp >> 6) & 0x3F));
            out += (char)(0x80 | (cp & 0x3F));
        }
    }

    bool string(std::string& out) {
        if (*p != '"') return fail("expected string");
        ++p;
        out.clear();
        while (*p && *p != '"') {
            char c = *p++;
            if (c == '\\') {
                char e = *p++;
                switch (e) {
                case '"': out += '"'; break;
                case '\\': out += '\\'; break;
                case '/': out += '/'; break;
                case 'b': out += '\b'; break;
                case 'f': out += '\f'; break;
                case 'n': out += '\n'; break;
                case 'r': out += '\r'; break;
                case 't': out += '\t'; break;
                case 'u': {
                    int cp = hex4(p);
                    if (cp < 0) return fail("bad \\u escape");
                    p += 4;
                    if (cp >= 0xD800 && cp <= 0xDBFF && p[0] == '\\' && p[1] == 'u') {
                        int lo = hex4(p + 2);
                        if (lo >= 0xDC00 && lo <= 0xDFFF) {
                            cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                            p += 6;
                        }
                    }
                    append_utf8(out, (unsigned)cp);
                    break;
                }
                default: return fail("bad escape");
                }
            } else {
                out += c;
            }
        }
        if (*p != '"') return fail("unterminated string");
        ++p;
        return true;
    }

    bool number(double& out) {
        char* end = nullptr;
        out = strtod(p, &end);
        if (end == p) return fail("bad number");
        p = end;
        return true;
    }

    bool value(JVal& v) {
        ws();
        if (!*p) return fail("unexpected end");
        if (*p == '{') {
            ++p; v.t = JVal::OBJ;
            ws();
            if (*p == '}') { ++p; return true; }
            for (;;) {
                ws();
                std::string key;
                if (!string(key)) return false;
                ws();
                if (*p != ':') return fail("expected ':'");
                ++p;
                v.o.emplace_back(key, JVal());
                if (!value(v.o.back().second)) return false;
                ws();
                if (*p == ',') { ++p; continue; }
                if (*p == '}') { ++p; return true; }
                return fail("expected ',' or '}'");
            }
        }
        if (*p == '[') {
            ++p; v.t = JVal::ARR;
            ws();
            if (*p == ']') { ++p; return true; }
            for (;;) {
                v.a.emplace_back();
                if (!value(v.a.back())) return false;
                ws();
                if (*p == ',') { ++p; continue; }
                if (*p == ']') { ++p; return true; }
                return fail("expected ',' or ']'");
            }
        }
        if (*p == '"') { v.t = JVal::STR; return string(v.s); }
        if (!strncmp(p, "true", 4)) { v.t = JVal::BOOL; v.b = true; p += 4; return true; }
        if (!strncmp(p, "false", 5)) { v.t = JVal::BOOL; v.b = false; p += 5; return true; }
        if (!strncmp(p, "null", 4)) { v.t = JVal::NUL; p += 4; return true; }
        if (*p == '-' || (*p >= '0' && *p <= '9')) { v.t = JVal::NUM; return number(v.n); }
        return fail("unexpected token");
    }
};

}  // namespace

bool json_parse(const char* text, JVal& out, char* err, int errcap) {
    if (!text) return false;
    Parser ps;
    ps.start = text;
    ps.p = text;
    ps.err = err;
    ps.errcap = errcap;
    out = JVal();
    if (!ps.value(out)) return false;
    ps.ws();
    if (*ps.p) return ps.fail("trailing garbage");
    return true;
}
