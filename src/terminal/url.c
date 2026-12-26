#include "terminal/url.h"

#include <string.h>

#include "terminal/utf8.h"

typedef enum {
    CELL_CLASS_SPACE = 0,
    CELL_CLASS_WORD  = 1,
    CELL_CLASS_PUNCT = 2
} CellClass;

static bool is_ascii_alnum(uint32_t cp)
{
    return (cp >= '0' && cp <= '9') ||
           (cp >= 'A' && cp <= 'Z') ||
           (cp >= 'a' && cp <= 'z');
}

static uint32_t ascii_lower(uint32_t cp)
{
    if (cp >= 'A' && cp <= 'Z')
        return cp + ('a' - 'A');
    return cp;
}

static bool is_unicode_space(uint32_t cp)
{
    if (cp == 0 || cp == ' ' || cp == '\t' || cp == 0x00A0u || cp == 0x1680u ||
        cp == 0x2028u || cp == 0x2029u || cp == 0x202Fu || cp == 0x205Fu ||
        cp == 0x3000u || cp == 0xFEFFu)
        return true;
    return (cp >= 0x2000u && cp <= 0x200Au);
}

static bool is_control_char(uint32_t cp)
{
    return (cp < 0x20u) || (cp == 0x7Fu) || (cp >= 0x80u && cp <= 0x9Fu);
}

static bool is_non_ascii_punct(uint32_t cp)
{
    if (cp >= 0x00A1u && cp <= 0x00BFu) return true; /* Latin-1 symbols/guillemets */
    if (cp == 0x00D7u || cp == 0x00F7u) return true; /* × ÷ */
    if (cp == 0x060Cu || cp == 0x061Bu || cp == 0x061Fu || cp == 0x06D4u) return true;
    if (cp >= 0x066Au && cp <= 0x066Du) return true; /* Arabic percent/star */
    if (cp >= 0x2010u && cp <= 0x2027u) return true; /* dashes, quotes, ellipsis */
    if (cp >= 0x2030u && cp <= 0x205Eu) return true; /* general punctuation */
    if (cp >= 0x2190u && cp <= 0x27BFu) return true; /* arrows, box drawing, dingbats */
    if (cp >= 0x3001u && cp <= 0x303Fu) return true; /* CJK symbols/punctuation */
    if (cp >= 0xFF01u && cp <= 0xFF0Fu) return true; /* fullwidth punct */
    if (cp >= 0xFF1Au && cp <= 0xFF20u) return true;
    if (cp >= 0xFF3Bu && cp <= 0xFF40u) return true;
    if (cp >= 0xFF5Bu && cp <= 0xFF65u) return true;
    return false;
}

static CellClass classify_codepoint(uint32_t cp)
{
    if (is_unicode_space(cp))
        return CELL_CLASS_SPACE;

    if (cp < 0x80u) {
        if (is_ascii_alnum(cp) || cp == '_' || cp == '-' ||
            cp == '.' || cp == '/' || cp == '~')
            return CELL_CLASS_WORD;
        return CELL_CLASS_PUNCT;
    }

    if (is_control_char(cp) || is_non_ascii_punct(cp))
        return CELL_CLASS_PUNCT;

    /* Non-ASCII letters, combining marks (incl. ZWNJ U+200C), Persian/Arabic/
     * Devanagari/CJK/Hangul/Cyrillic/Greek/etc. */
    return CELL_CLASS_WORD;
}

static bool is_url_body_char(uint32_t cp)
{
    if (cp == 0 || is_control_char(cp) || is_unicode_space(cp))
        return false;

    if (cp < 0x80u) {
        switch (cp) {
        case '<':
        case '>':
        case '"':
        case '`':
        case '\\':
        case '^':
        case '|':
            return false;
        default:
            return true;
        }
    }

    /* Stop at common quoting delimiters wrapping URLs in prose/UI. */
    if (cp == 0x00ABu || cp == 0x00BBu || /* « » */
        cp == 0x2018u || cp == 0x2019u || /* ‘ ’ */
        cp == 0x201Cu || cp == 0x201Du || /* “ ” */
        cp == 0x3001u || cp == 0x3002u || /* 、 。 */
        cp == 0x3008u || cp == 0x3009u || /* 〈 〉 */
        cp == 0x300Au || cp == 0x300Bu || /* 《 》 */
        cp == 0x300Cu || cp == 0x300Du || /* 「 」 */
        cp == 0x300Eu || cp == 0x300Fu || /* 『 』 */
        cp == 0x3010u || cp == 0x3011u || /* 【 】 */
        cp == 0xFF08u || cp == 0xFF09u || /* （ ） */
        cp == 0xFF0Cu || cp == 0xFF0Eu || /* ， ． */
        cp == 0xFF1Cu || cp == 0xFF1Eu)   /* ＜ ＞ */
        return false;

    /* Reject box-drawing/block/arrow characters often framing terminal panes. */
    if (cp >= 0x2500u && cp <= 0x25FFu)
        return false;

    return true;
}

static bool is_trailing_trim_punct(uint32_t cp)
{
    switch (cp) {
    case '.':
    case ',':
    case ';':
    case ':':
    case '!':
    case '?':
    case '\'':
    case '"':
    case 0x060Cu: /* ، */
    case 0x061Bu: /* ؛ */
    case 0x061Fu: /* ؟ */
    case 0x06D4u: /* ۔ */
        return true;
    default:
        return false;
    }
}

static bool matching_open_delim(uint32_t close_cp, uint32_t *out_open)
{
    switch (close_cp) {
    case ')': *out_open = '('; return true;
    case ']': *out_open = '['; return true;
    case '}': *out_open = '{'; return true;
    case '>': *out_open = '<'; return true;
    default:  return false;
    }
}

static bool is_valid_before_scheme(const TerminalCell *cells, int start)
{
    if (start <= 0)
        return true;

    int prev = start - 1;
    while (prev > 0 && cells[prev].width == 0)
        prev--;

    uint32_t cp = cells[prev].codepoint;
    if (is_ascii_alnum(cp) || cp == '+' || cp == '-' || cp == '.')
        return false;
    return true;
}

typedef enum {
    SCHEME_NONE   = 0,
    SCHEME_HTTPS  = 1,
    SCHEME_HTTP   = 2,
    SCHEME_FILE   = 3,
    SCHEME_MAILTO = 4
} UrlScheme;

static UrlScheme match_scheme(const TerminalCell *cells,
                              int cols,
                              int start,
                              int *out_after_col)
{
    static const struct {
        UrlScheme   kind;
        const char *prefix;
        int         len;
    } schemes[] = {
        { SCHEME_HTTPS,  "https://", 8 },
        { SCHEME_HTTP,   "http://",  7 },
        { SCHEME_FILE,   "file://",  7 },
        { SCHEME_MAILTO, "mailto:",  7 },
    };

    if (!is_valid_before_scheme(cells, start))
        return SCHEME_NONE;

    for (size_t s = 0; s < sizeof(schemes) / sizeof(schemes[0]); s++) {
        int pos = start;
        bool matched = true;
        for (int k = 0; k < schemes[s].len; k++) {
            while (pos < cols && cells[pos].width == 0)
                pos++;
            if (pos >= cols || cells[pos].combining[0] != 0 ||
                cells[pos].combining[1] != 0 ||
                ascii_lower(cells[pos].codepoint) != (uint32_t)schemes[s].prefix[k]) {
                matched = false;
                break;
            }
            pos++;
        }
        if (matched) {
            *out_after_col = pos;
            return schemes[s].kind;
        }
    }
    return SCHEME_NONE;
}

static bool has_unmatched_close(const TerminalCell *cells,
                                int start,
                                int last_base,
                                uint32_t open_cp,
                                uint32_t close_cp)
{
    int open_count = 0;
    int close_count = 0;
    for (int i = start; i <= last_base; i++) {
        if (cells[i].width == 0)
            continue;
        if (cells[i].codepoint == open_cp)
            open_count++;
        else if (cells[i].codepoint == close_cp)
            close_count++;
    }
    return close_count > open_count;
}

static bool validate_url_body(const TerminalCell *cells,
                              UrlScheme scheme,
                              int body_start,
                              int last_base)
{
    if (body_start > last_base)
        return false;

    if (scheme == SCHEME_HTTPS || scheme == SCHEME_HTTP) {
        int host_chars = 0;
        for (int i = body_start; i <= last_base; i++) {
            if (cells[i].width == 0)
                continue;
            uint32_t cp = cells[i].codepoint;
            if (cp == '/' || cp == '?' || cp == '#')
                break;
            if (cp == ':' && host_chars == 0)
                return false;
            host_chars++;
        }
        return host_chars > 0;
    }

    if (scheme == SCHEME_FILE) {
        for (int i = body_start; i <= last_base; i++) {
            if (cells[i].width != 0)
                return true;
        }
        return false;
    }

    if (scheme == SCHEME_MAILTO) {
        int before_at = 0;
        int after_at = 0;
        bool seen_at = false;
        for (int i = body_start; i <= last_base; i++) {
            if (cells[i].width == 0)
                continue;
            uint32_t cp = cells[i].codepoint;
            if (cp == '?' || cp == '#')
                break;
            if (cp == '@') {
                if (seen_at)
                    return false;
                seen_at = true;
                continue;
            }
            if (!seen_at)
                before_at++;
            else
                after_at++;
        }
        return seen_at && before_at > 0 && after_at > 0;
    }

    return false;
}

static bool encode_uri_cells(const TerminalCell *cells,
                             int start,
                             int end_col,
                             char *out_uri,
                             size_t out_cap)
{
    char tmp[TERM_MAX_URI_BYTES];
    size_t pos = 0;

    for (int i = start; i <= end_col; i++) {
        if (cells[i].width == 0)
            continue;

        uint32_t cps[3] = {
            cells[i].codepoint,
            cells[i].combining[0],
            cells[i].combining[1]
        };

        for (int k = 0; k < 3; k++) {
            uint32_t cp = cps[k];
            if (cp == 0 || is_control_char(cp))
                continue;
            char enc[4];
            size_t n = utf8_encode(cp, enc);
            if (pos + n >= TERM_MAX_URI_BYTES)
                return false;
            memcpy(tmp + pos, enc, n);
            pos += n;
        }
    }

    if (pos == 0)
        return false;
    tmp[pos] = '\0';

    if (out_uri) {
        if (out_cap <= pos)
            return false;
        memcpy(out_uri, tmp, pos + 1);
    }
    return true;
}

bool url_find_at_col(const TerminalCell *cells,
                     int cols,
                     int col,
                     int *out_start_col,
                     int *out_end_col,
                     char *out_uri,
                     size_t out_cap)
{
    if (!cells || cols <= 0 || col < 0 || col >= cols)
        return false;

    int target = col;
    while (target > 0 && cells[target].width == 0)
        target--;

    for (int i = 0; i <= target; ) {
        if (cells[i].width == 0) {
            i++;
            continue;
        }

        int body_start = i;
        UrlScheme scheme = match_scheme(cells, cols, i, &body_start);
        if (scheme == SCHEME_NONE) {
            i++;
            continue;
        }

        int scan = body_start;
        int last_base = body_start - 1;
        while (scan < cols) {
            if (cells[scan].width == 0) {
                scan++;
                continue;
            }
            if (!is_url_body_char(cells[scan].codepoint))
                break;
            last_base = scan;
            scan++;
        }

        while (last_base >= body_start) {
            while (last_base >= body_start && cells[last_base].width == 0)
                last_base--;
            if (last_base < body_start)
                break;

            uint32_t cp = cells[last_base].codepoint;
            uint32_t open_cp = 0;
            if (is_trailing_trim_punct(cp) ||
                (matching_open_delim(cp, &open_cp) &&
                 has_unmatched_close(cells, i, last_base, open_cp, cp))) {
                last_base--;
                continue;
            }
            break;
        }

        if (validate_url_body(cells, scheme, body_start, last_base)) {
            int end_col = last_base;
            while (end_col + 1 < cols && cells[end_col + 1].width == 0)
                end_col++;

            if (target >= i && target <= end_col) {
                if (!encode_uri_cells(cells, i, end_col, out_uri, out_cap))
                    return false;
                if (out_start_col)
                    *out_start_col = i;
                if (out_end_col)
                    *out_end_col = end_col;
                return true;
            }
            i = scan;
        } else {
            i = body_start;
        }
    }

    return false;
}

bool url_word_bounds_at_col(const TerminalCell *cells,
                            int cols,
                            int col,
                            int *out_start_col,
                            int *out_end_col)
{
    if (!cells || cols <= 0 || col < 0 || col >= cols)
        return false;

    int base = col;
    while (base > 0 && cells[base].width == 0)
        base--;

    CellClass cls = classify_codepoint(cells[base].codepoint);

    int start = base;
    while (start > 0) {
        int prev_base = start - 1;
        while (prev_base > 0 && cells[prev_base].width == 0)
            prev_base--;
        if (cells[prev_base].width == 0)
            break;
        if (classify_codepoint(cells[prev_base].codepoint) != cls)
            break;
        start = prev_base;
    }

    int end = base;
    while (end + 1 < cols && cells[end + 1].width == 0)
        end++;

    while (end + 1 < cols) {
        int next = end + 1;
        if (cells[next].width == 0) {
            end = next;
            continue;
        }
        if (classify_codepoint(cells[next].codepoint) != cls)
            break;
        end = next;
        while (end + 1 < cols && cells[end + 1].width == 0)
            end++;
    }

    if (out_start_col)
        *out_start_col = start;
    if (out_end_col)
        *out_end_col = end;
    return true;
}
