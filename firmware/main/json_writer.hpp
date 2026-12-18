#pragma once

#include <cstddef>

/// Bounded, allocation-free JSON writer.
///
/// The device has no room for a general JSON library and no tolerance for a
/// buffer overrun on a payload that is transmitted every 200 ms, so this is a
/// small streaming writer with three properties:
///
///   * it never writes past `cap`, and `finish()` fails if anything was lost;
///   * a failed call is sticky (`ok()` stays false), so a caller can do a whole
///     object and check once at the end;
///   * it tracks commas and object/array nesting, which is the part hand-rolled
///     sprintf payloads always get wrong.
///
/// Usage:
///     char buf[256];
///     JsonWriter w(buf, sizeof(buf));
///     w.begin_object();
///     w.key("seq"); w.integer(7);
///     w.key("level"); w.str("AWAKE");
///     w.end_object();
///     if (!w.finish()) { /* payload did not fit */ }
class JsonWriter {
public:
    JsonWriter(char *buf, std::size_t cap);

    bool ok() const { return m_ok; }
    /// Writes the terminating NUL and returns false if anything failed or the
    /// payload did not fit.
    bool finish();
    /// Bytes written, excluding the NUL.
    std::size_t size() const { return m_len; }
    const char *c_str() const { return m_buf; }

    bool begin_object();
    bool end_object();
    bool begin_array();
    bool end_array();

    bool key(const char *k);
    bool str(const char *s);
    bool integer(long long v);
    bool number(double v, int decimals = 2);
    bool boolean(bool b);
    bool null_value();

private:
    static constexpr int MAX_DEPTH = 6;

    bool put(char c);
    bool raw(const char *s);
    /// Emit a comma if the current container already has a member, then mark
    /// it as non-empty.
    bool before_value();
    bool escape(const char *s);

    char *m_buf = nullptr;
    std::size_t m_cap = 0;
    std::size_t m_len = 0;
    bool m_ok = false;
    bool m_finished = false;

    int m_depth = 0;
    bool m_is_object[MAX_DEPTH] = {false};
    bool m_need_comma[MAX_DEPTH] = {false};
    bool m_after_key = false;
};
