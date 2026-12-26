#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "terminal/utf8.h"

/* Hard protocol bounds (blueprint sections 8.1 and 13). */
#define TERM_PARSER_MAX_PARAMS        16u
#define TERM_PARSER_MAX_SUBPARAMS     8u
#define TERM_PARSER_MAX_INTERMEDIATES 4u
#define TERM_PARSER_MAX_PARAM_VALUE   65535u
#define TERM_PARSER_MAX_STRING_LEN    4096u
#define TERM_PARSER_MAX_OSC52_LEN     1500000u
#define TERM_PARSER_MAX_APC_LEN       (16u * 1024u * 1024u)

/* One CSI (or DCS) parameter slot, with optional ':' sub-parameters
 * (e.g. SGR 38:2::R:G:B or 38:5:idx). */
typedef struct {
    uint16_t value;                                 /* clamped to 0..65535 */
    bool     present;                               /* true if digits appeared */
    uint8_t  subparam_count;                        /* count of ':' sub-params (0..8) */
    uint16_t subparams[TERM_PARSER_MAX_SUBPARAMS];  /* each clamped to 0..65535 */
    bool     subparam_present[TERM_PARSER_MAX_SUBPARAMS];
} TerminalCsiParam;

/* Parsed CSI (or DCS header) sequence passed to callbacks. */
typedef struct {
    uint8_t          private_marker; /* 0 if none, else 0x3C..0x3F ('<','=','>','?') */
    uint8_t          intermediates[TERM_PARSER_MAX_INTERMEDIATES];
    size_t           intermediate_count;
    TerminalCsiParam params[TERM_PARSER_MAX_PARAMS];
    size_t           param_count;
    uint8_t          final_byte;     /* 0x40..0x7E */
} TerminalCsi;

/* Parser callbacks. Any pointer may be NULL to ignore that event class.
 * The parser holds no SDL or process references. */
typedef struct {
    /* Printable decoded Unicode codepoint in GROUND state. */
    void (*print)(void *user, uint32_t codepoint);

    /* C0 control byte (0x00..0x1F) executed immediately. */
    void (*execute)(void *user, uint8_t control_byte);

    /* ESC sequence dispatch (intermediates are 0x20..0x2F, final is 0x30..0x7E). */
    void (*esc_dispatch)(void *user,
                         const uint8_t *intermediates,
                         size_t intermediate_count,
                         uint8_t final_byte);

    /* CSI sequence dispatch (final is 0x40..0x7E). */
    void (*csi_dispatch)(void *user, const TerminalCsi *csi);

    /* OSC string dispatch on BEL (0x07) or ST (ESC \).
     * data is UTF-8 decoded with invalid bytes replaced by U+FFFD, capped at
     * TERM_PARSER_MAX_STRING_LEN bytes (not NUL-terminated).
     * truncated is true if the payload exceeded TERM_PARSER_MAX_STRING_LEN. */
    void (*osc_dispatch)(void *user,
                         const uint8_t *data,
                         size_t len,
                         bool truncated);

    /* DCS stream callbacks. Unsupported callers may leave all three NULL;
     * DCS bodies are still safely consumed up to ST. */
    void (*dcs_hook)(void *user, const TerminalCsi *header);
    void (*dcs_put)(void *user, uint8_t byte);
    void (*dcs_unhook)(void *user);

    /* APC string dispatch on ST (ESC \). Used for Kitty Graphics Protocol.
     * data is raw bytes (not NUL-terminated), capped at TERM_PARSER_MAX_APC_LEN.
     * When NULL, APC bodies are consumed without heap allocation. */
    void (*apc_dispatch)(void *user,
                         const uint8_t *data,
                         size_t len,
                         bool truncated);
} TerminalParserCallbacks;

/* DEC ANSI parser states (Paul Williams state machine adapted for UTF-8).
 * All 8-bit C1 (0x80..0x9F) transitions are disabled in EVERY state so UTF-8
 * continuation bytes (including Persian/Arabic/Cyrillic/CJK) stay intact. */
typedef enum {
    TERM_STATE_GROUND = 0,
    TERM_STATE_ESCAPE,
    TERM_STATE_ESCAPE_INTERMEDIATE,
    TERM_STATE_CSI_ENTRY,
    TERM_STATE_CSI_PARAM,
    TERM_STATE_CSI_INTERMEDIATE,
    TERM_STATE_CSI_IGNORE,
    TERM_STATE_DCS_ENTRY,
    TERM_STATE_DCS_PARAM,
    TERM_STATE_DCS_INTERMEDIATE,
    TERM_STATE_DCS_PASSTHROUGH,
    TERM_STATE_DCS_IGNORE,
    TERM_STATE_OSC_STRING,
    TERM_STATE_SOS_PM_APC_STRING
} TerminalParserState;

/* Tracks whether ESC was entered from inside a string state to recognize
 * 7-bit ST (ESC \). */
typedef enum {
    TERM_ST_NONE = 0,
    TERM_ST_OSC,
    TERM_ST_DCS,
    TERM_ST_SOS_PM_APC
} TerminalStSource;

typedef struct {
    TerminalParserState     state;
    TerminalStSource        st_source;
    bool                    dcs_hooked;

    TerminalParserCallbacks callbacks;
    void                   *user;

    /* Current ESC/CSI/DCS parameter & intermediate collection. */
    TerminalCsi             csi;
    bool                    in_subparam;
    bool                    param_overflow;
    bool                    subparam_overflow;
    bool                    has_param_activity;
    bool                    intermediate_overflow;

    /* Incremental UTF-8 decoder for GROUND text. */
    Utf8Decoder             ground_utf8;

    /* Incremental UTF-8 decoder and bounded buffer for OSC payloads. */
    Utf8Decoder             osc_utf8;
    uint8_t                 osc_buf[TERM_PARSER_MAX_STRING_LEN];
    size_t                  osc_len;
    bool                    osc_truncated;
    uint8_t                *osc_dyn;
    size_t                  osc_dyn_cap;
    bool                    osc_is_52;

    /* Lazily allocated buffer for APC payloads (only when apc_dispatch != NULL). */
    bool                    in_apc;
    uint8_t                *apc_buf;
    size_t                  apc_len;
    size_t                  apc_cap;
    bool                    apc_truncated;

    /* Bounded byte counter for DCS / SOS / PM / APC consumption tracking. */
    size_t                  str_len;
    bool                    str_truncated;
} TerminalParser;

/* Initialize (or reinitialize) parser with callbacks and user pointer. */
void terminal_parser_init(TerminalParser *p,
                          const TerminalParserCallbacks *callbacks,
                          void *user);

/* Reset parser state back to GROUND, preserving registered callbacks. */
void terminal_parser_reset(TerminalParser *p);

/* Free any lazily allocated dynamic OSC 52 / APC buffers. */
void terminal_parser_destroy(TerminalParser *p);

/* Feed an arbitrary chunk of PTY output bytes into the parser.
 * State persists across calls; feeding byte-by-byte produces identical events. */
void terminal_parser_feed(TerminalParser *p, const uint8_t *data, size_t len);

/* Read current parser state (primarily for unit tests). */
static inline TerminalParserState terminal_parser_state(const TerminalParser *p)
{
    return p->state;
}
