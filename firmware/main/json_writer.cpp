#include "json_writer.hpp"

#include <cmath>
#include <cstdio>

namespace {

bool needs_escape(unsigned char c)
{
    return c < 0x20 || c == '"' || c == '\\';
}

} // namespace

JsonWriter::JsonWriter(char *buf, std::size_t cap) : m_buf(buf), m_cap(cap)
{
    m_ok = (buf != nullptr && cap > 1);
    if (m_buf != nullptr && m_cap > 0) {
        m_buf[0] = '\0';
    }
}

bool JsonWriter::put(char c)
{
    if (!m_ok) {
        return false;
    }
    // Always keep one byte for the terminator, so c_str() is safe mid-build.
    if (m_len + 1 >= m_cap) {
        m_ok = false;
        return false;
    }
    m_buf[m_len++] = c;
    m_buf[m_len] = '\0';
    return true;
}

bool JsonWriter::raw(const char *s)
{
    if (s == nullptr) {
        m_ok = false;
        return false;
    }
    for (; *s != '\0'; ++s) {
        if (!put(*s)) {
            return false;
        }
    }
    return m_ok;
}

bool JsonWriter::before_value()
{
    if (!m_ok) {
        return false;
    }
    if (m_depth == 0) {
        // Exactly one root value is allowed.
        if (m_len > 0) {
            m_ok = false;
            return false;
        }
        return true;
    }
    if (m_after_key) {
        // The key already emitted `"k":`.
        m_after_key = false;
        return true;
    }
    if (m_need_comma[m_depth - 1]) {
        if (!put(',')) {
            return false;
        }
    }
    m_need_comma[m_depth - 1] = true;
    return true;
}

bool JsonWriter::escape(const char *s)
{
    if (s == nullptr) {
        m_ok = false;
        return false;
    }
    if (!put('"')) {
        return false;
    }
    for (const char *p = s; *p != '\0'; ++p) {
        const unsigned char c = (unsigned char)*p;
        if (c == '"' || c == '\\') {
            if (!put('\\') || !put((char)c)) {
                return false;
            }
        } else if (c == '\n') {
            if (!raw("\\n")) {
                return false;
            }
        } else if (c == '\r') {
            if (!raw("\\r")) {
                return false;
            }
        } else if (c == '\t') {
            if (!raw("\\t")) {
                return false;
            }
        } else if (needs_escape(c)) {
            char tmp[7];
            std::snprintf(tmp, sizeof(tmp), "\\u%04x", c);
            if (!raw(tmp)) {
                return false;
            }
        } else {
            if (!put((char)c)) {
                return false;
            }
        }
    }
    return put('"');
}

bool JsonWriter::begin_object()
{
    if (!before_value() || m_depth >= MAX_DEPTH) {
        m_ok = false;
        return false;
    }
    if (!put('{')) {
        return false;
    }
    m_is_object[m_depth] = true;
    m_need_comma[m_depth] = false;
    ++m_depth;
    return true;
}

bool JsonWriter::end_object()
{
    if (!m_ok || m_depth <= 0 || !m_is_object[m_depth - 1] || m_after_key) {
        m_ok = false;
        return false;
    }
    --m_depth;
    return put('}');
}

bool JsonWriter::begin_array()
{
    if (!before_value() || m_depth >= MAX_DEPTH) {
        m_ok = false;
        return false;
    }
    if (!put('[')) {
        return false;
    }
    m_is_object[m_depth] = false;
    m_need_comma[m_depth] = false;
    ++m_depth;
    return true;
}

bool JsonWriter::end_array()
{
    if (!m_ok || m_depth <= 0 || m_is_object[m_depth - 1] || m_after_key) {
        m_ok = false;
        return false;
    }
    --m_depth;
    return put(']');
}

bool JsonWriter::key(const char *k)
{
    if (!m_ok || k == nullptr || m_depth <= 0 || !m_is_object[m_depth - 1] || m_after_key) {
        m_ok = false;
        return false;
    }
    if (!before_value() || !escape(k) || !put(':')) {
        return false;
    }
    m_after_key = true;
    return true;
}

bool JsonWriter::str(const char *s)
{
    return before_value() && escape(s);
}

bool JsonWriter::integer(long long v)
{
    if (!before_value()) {
        return false;
    }
    char tmp[24];
    std::snprintf(tmp, sizeof(tmp), "%lld", v);
    return raw(tmp);
}

bool JsonWriter::number(double v, int decimals)
{
    if (!before_value()) {
        return false;
    }
    if (!std::isfinite(v)) {
        // JSON has no NaN/Inf; a null is honest and still parses.
        return raw("null");
    }
    if (decimals < 0) {
        decimals = 0;
    }
    if (decimals > 6) {
        decimals = 6;
    }
    char tmp[32];
    std::snprintf(tmp, sizeof(tmp), "%.*f", decimals, v);
    return raw(tmp);
}

bool JsonWriter::boolean(bool b)
{
    return before_value() && raw(b ? "true" : "false");
}

bool JsonWriter::null_value()
{
    return before_value() && raw("null");
}

bool JsonWriter::finish()
{
    if (m_finished) {
        return m_ok;
    }
    m_finished = true;
    if (!m_ok || m_depth != 0 || m_buf == nullptr || m_cap == 0) {
        m_ok = false;
        if (m_buf != nullptr && m_cap > 0) {
            m_buf[0] = '\0';
        }
        return false;
    }
    m_buf[m_len] = '\0';
    return true;
}
