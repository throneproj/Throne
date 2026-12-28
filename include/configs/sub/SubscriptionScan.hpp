#pragma once

#include <QByteArray>

#include <cctype>
#include <cstddef>
#include <string_view>
#include <utility>

// Allocation-free scanning over a subscription body; items are views into the caller's buffer.
namespace Subscription::scan {
    inline bool isSpace(char c) {
        return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f';
    }

    inline bool isBase64Char(char c) {
        return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '+' || c == '/' || c == '=';
    }

    inline unsigned char byteAt(std::string_view s, std::size_t i) {
        return static_cast<unsigned char>(s[i]);
    }

    inline std::string_view trim(std::string_view s) {
        for (;;) {
            if (!s.empty() && isSpace(s.front())) {
                s.remove_prefix(1);
            } else if (s.size() >= 2 && byteAt(s, 0) == 0xC2 && byteAt(s, 1) == 0xA0) {
                s.remove_prefix(2);
            } else if (s.size() >= 3 && byteAt(s, 0) == 0xEF && byteAt(s, 1) == 0xBB && byteAt(s, 2) == 0xBF) {
                s.remove_prefix(3);
            } else {
                break;
            }
        }
        for (;;) {
            if (!s.empty() && isSpace(s.back())) {
                s.remove_suffix(1);
            } else if (s.size() >= 2 && byteAt(s, s.size() - 2) == 0xC2 && byteAt(s, s.size() - 1) == 0xA0) {
                s.remove_suffix(2);
            } else {
                break;
            }
        }
        return s;
    }

    inline std::string_view view(const QByteArray &buf) {
        return {buf.constData(), static_cast<std::size_t>(buf.size())};
    }

    inline void trimInPlace(QByteArray &buf) {
        const auto kept = trim(view(buf));
        const auto front = static_cast<qsizetype>(kept.data() - buf.constData());
        buf.chop(buf.size() - front - static_cast<qsizetype>(kept.size()));
        buf.remove(0, front);
    }

    inline bool startsWithNoCase(std::string_view s, std::string_view lowerPrefix) {
        if (s.size() < lowerPrefix.size()) return false;
        for (std::size_t i = 0; i < lowerPrefix.size(); ++i) {
            char c = s[i];
            if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
            if (c != lowerPrefix[i]) return false;
        }
        return true;
    }

    // "ssr" for "ssr://...": the RFC 3986 scheme grammar, so plain text and "#key: value" metadata never qualify.
    inline std::string_view linkScheme(std::string_view line) {
        const auto sep = line.find("://");
        if (sep == std::string_view::npos || sep == 0 || !std::isalpha(byteAt(line, 0))) return {};
        for (std::size_t i = 1; i < sep; ++i) {
            const auto c = byteAt(line, i);
            if (!std::isalnum(c) && c != '+' && c != '.' && c != '-') return {};
        }
        return line.substr(0, sep);
    }

    // Index of the bracket closing the one at `open`, honouring JSON string escapes; npos when unbalanced.
    inline std::size_t matchingClose(std::string_view s, std::size_t open) {
        int depth = 0;
        bool inString = false;
        bool escaped = false;
        for (std::size_t i = open; i < s.size(); ++i) {
            const char c = s[i];
            if (inString) {
                if (escaped) escaped = false;
                else if (c == '\\') escaped = true;
                else if (c == '"') inString = false;
                continue;
            }
            if (c == '"') {
                inString = true;
            } else if (c == '{' || c == '[') {
                ++depth;
            } else if (c == '}' || c == ']') {
                if (--depth == 0) return i;
            }
        }
        return std::string_view::npos;
    }

    // A copy without the `//` and `/* */` comments outside JSON strings, which sing-box and Xray skip. Each code point
    // of a comment becomes one space and line breaks stay, so the Android port gives the same text and lines.
    inline QByteArray stripJsonComments(std::string_view s) {
        QByteArray out;
        out.reserve(static_cast<qsizetype>(s.size()));
        bool inString = false;
        for (std::size_t i = 0; i < s.size(); ++i) {
            const char c = s[i];
            if (inString) {
                out += c;
                if (c == '\\' && i + 1 < s.size()) out += s[++i];
                else if (c == '"') inString = false;
                continue;
            }
            if (c == '/' && i + 1 < s.size() && (s[i + 1] == '/' || s[i + 1] == '*')) {
                const bool block = s[i + 1] == '*';
                const auto found = block ? s.find("*/", i + 2) : s.find('\n', i + 2);
                const auto end = found == std::string_view::npos ? s.size() : block ? found + 2 : found;
                for (std::size_t j = i; j < end; ++j) {
                    const auto b = byteAt(s, j);
                    if (b == '\n' || b == '\r') out += static_cast<char>(b);
                    else if ((b & 0xC0) != 0x80) out += ' ';
                }
                i = end - 1;
                continue;
            }
            if (c == '"') inString = true;
            out += c;
        }
        return out;
    }

    // Same segments as QString::split('\n'); `fn` returns false to stop.
    template <typename F>
    void forEachLine(std::string_view s, F &&fn) {
        std::size_t idx = 0;
        for (;;) {
            const std::size_t nl = s.find('\n', idx);
            if (nl == std::string_view::npos) {
                fn(s.substr(idx));
                return;
            }
            if (!fn(s.substr(idx, nl - idx))) return;
            idx = nl + 1;
        }
    }

    // One item per line, except that a line opening a bracket yields the whole balanced block.
    template <typename F>
    void forEachItem(std::string_view s, F &&fn) {
        const std::size_t n = s.size();
        std::size_t idx = 0;
        // A bracket that never closes is searched for up to the end of the text, so only so many get a try.
        int unclosed = 0;
        while (idx < n) {
            if (s[idx] == '\n') {
                ++idx;
                continue;
            }
            if ((s[idx] == '{' || s[idx] == '[') && unclosed < 64) {
                if (const auto end = matchingClose(s, idx); end != std::string_view::npos) {
                    fn(s.substr(idx, end - idx + 1));
                    idx = end + 1;
                    continue;
                }
                ++unclosed;
            }
            std::size_t nl = s.find('\n', idx);
            if (nl == std::string_view::npos) nl = n;
            fn(s.substr(idx, nl - idx));
            idx = nl + 1;
        }
    }

    inline bool looksLikeBase64(std::string_view s) {
        if (s.empty()) return false;
        for (const char c : s) {
            if (!isBase64Char(c)) return false;
        }
        return true;
    }

    // The url-safe alphabet, which only counts when a '-' or '_' proves it is not standard base64.
    inline bool looksLikeUrlSafeBase64(std::string_view s) {
        bool urlSafe = false;
        for (const char c : s) {
            if (c == '-' || c == '_') urlSafe = true;
            else if (c == '+' || c == '/' || !isBase64Char(c)) return false;
        }
        return urlSafe;
    }

    // A single base64 body wrapped at a fixed column, as `base64` and MIME emit it: only its last line is shorter or padded.
    inline bool looksLikeWrappedBase64(std::string_view s) {
        std::size_t width = 0;
        std::size_t lines = 0;
        bool sawLast = false;
        bool standard = false;
        bool urlSafe = false;
        bool ok = true;
        forEachLine(s, [&](std::string_view raw) {
            auto line = raw;
            while (!line.empty() && isSpace(line.back())) line.remove_suffix(1);
            if (line.empty()) return true;
            for (const char c : line) {
                if (c == '-' || c == '_') urlSafe = true;
                else if (c == '+' || c == '/') standard = true;
                else if (!isBase64Char(c)) {
                    ok = false;
                    break;
                }
            }
            ok = ok && !(standard && urlSafe);
            if (!ok) return false;
            ++lines;
            if (width == 0) width = line.size();
            if (line.size() > width || sawLast) {
                ok = false;
                return false;
            }
            sawLast = line.size() < width || line.back() == '=';
            return true;
        });
        return ok && lines >= 2 && width % 4 == 0;
    }

    inline QByteArray decodeBase64(std::string_view s, QByteArray::Base64Options options = QByteArray::Base64Encoding) {
        const auto raw = QByteArray::fromRawData(s.data(), static_cast<qsizetype>(s.size()));
        const auto result = QByteArray::fromBase64Encoding(raw, options | QByteArray::AbortOnBase64DecodingErrors);
        return result ? result.decoded : QByteArray();
    }

    // What a base64 blob without line breaks holds, in the standard or the URL-safe alphabet; empty for any other text.
    inline QByteArray decodeBlob(std::string_view s) {
        if (looksLikeBase64(s)) return decodeBase64(s);
        if (looksLikeUrlSafeBase64(s)) return decodeBase64(s, QByteArray::Base64UrlEncoding);
        return {};
    }

    // Links and the comments between them, with no link cut off at either end.
    inline bool holdsWholeLinks(std::string_view s) {
        bool whole = !linkScheme(trim(s)).empty();
        forEachLine(s, [&](std::string_view line) {
            line = trim(line);
            if (!line.empty() && line.front() != '#' && !line.starts_with("//") && linkScheme(line).empty()) whole = false;
            return whole;
        });
        return whole;
    }

    // One blob per server, all of the same length; the line breaks of a wrapped blob fall inside its links instead.
    inline bool isBlobPerLine(std::string_view s) {
        bool whole = true;
        forEachLine(s, [&](std::string_view line) {
            line = trim(line);
            if (line.empty()) return true;
            const auto decoded = decodeBlob(line);
            whole = holdsWholeLinks(view(decoded));
            return whole;
        });
        return whole;
    }

    // Trims a document, and decodes one that is a single base64 blob, be it wrapped or not.
    inline void unwrapDocument(QByteArray &body) {
        trimInPlace(body);
        const auto text = view(body);
        const bool urlSafe = body.contains('-') || body.contains('_');
        auto decoded = looksLikeWrappedBase64(text) && !isBlobPerLine(text)
                           ? QByteArray::fromBase64(body, urlSafe ? QByteArray::Base64UrlEncoding : QByteArray::Base64Encoding)
                           : decodeBlob(text);
        if (!decoded.isEmpty()) body = std::move(decoded);
    }
}
