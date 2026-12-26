#include "terminal/parser.h"

#include <stdlib.h>
#include <string.h>

#include "terminal/asm.h"

static void emit_print(TerminalParser *p, uint32_t cp)
{
    if (p->callbacks.print != NULL) {
        p->callbacks.print(p->user, cp);
    }
}

static void emit_execute(TerminalParser *p, uint8_t byte)
{
    if (p->callbacks.execute != NULL) {
        p->callbacks.execute(p->user, byte);
    }
}

static void flush_ground_utf8(TerminalParser *p)
{
    uint32_t cp;
    if (utf8_decoder_flush(&p->ground_utf8, &cp) > 0u) {
        emit_print(p, cp);
    }
}

static void clear_csi(TerminalParser *p)
{
    memset(&p->csi, 0, sizeof(p->csi));
    p->in_subparam = false;
    p->param_overflow = false;
    p->subparam_overflow = false;
    p->has_param_activity = false;
    p->intermediate_overflow = false;
}

static void collect_intermediate(TerminalParser *p, uint8_t byte)
{
    if (p->csi.intermediate_count < TERM_PARSER_MAX_INTERMEDIATES) {
        p->csi.intermediates[p->csi.intermediate_count++] = byte;
    } else {
        p->intermediate_overflow = true;
    }
}

static void ensure_active_param(TerminalParser *p)
{
    if (!p->has_param_activity) {
        p->has_param_activity = true;
        p->csi.param_count = 1u;
    }
}

static void param_put_digit(TerminalParser *p, uint8_t byte)
{
    ensure_active_param(p);
    if (p->param_overflow) {
        return;
    }

    uint32_t digit = (uint32_t)(byte - (uint8_t)'0');
    TerminalCsiParam *slot = &p->csi.params[p->csi.param_count - 1u];

    if (p->in_subparam) {
        if (p->subparam_overflow) {
            return;
        }
        uint8_t si = (uint8_t)(slot->subparam_count - 1u);
        uint32_t v = (uint32_t)slot->subparams[si] * 10u + digit;
        if (v > TERM_PARSER_MAX_PARAM_VALUE) {
            v = TERM_PARSER_MAX_PARAM_VALUE;
        }
        slot->subparams[si] = (uint16_t)v;
        slot->subparam_present[si] = true;
    } else {
        uint32_t v = (uint32_t)slot->value * 10u + digit;
        if (v > TERM_PARSER_MAX_PARAM_VALUE) {
            v = TERM_PARSER_MAX_PARAM_VALUE;
        }
        slot->value = (uint16_t)v;
        slot->present = true;
    }
}

static void param_next(TerminalParser *p)
{
    ensure_active_param(p);
    p->in_subparam = false;
    p->subparam_overflow = false;

    if (!p->param_overflow) {
        if (p->csi.param_count < TERM_PARSER_MAX_PARAMS) {
            p->csi.param_count++;
        } else {
            p->param_overflow = true;
        }
    }
}

static void param_next_subparam(TerminalParser *p)
{
    ensure_active_param(p);
    p->in_subparam = true;

    if (!p->param_overflow && !p->subparam_overflow) {
        TerminalCsiParam *slot = &p->csi.params[p->csi.param_count - 1u];
        if (slot->subparam_count < TERM_PARSER_MAX_SUBPARAMS) {
            slot->subparam_count++;
        } else {
            p->subparam_overflow = true;
        }
    }
}

static void osc_start(TerminalParser *p)
{
    utf8_decoder_reset(&p->osc_utf8);
    p->osc_len = 0u;
    p->osc_truncated = false;
    p->osc_is_52 = false;
}

static bool osc_ensure_dyn(TerminalParser *p, size_t needed)
{
    if (needed <= p->osc_dyn_cap) {
        return true;
    }
    size_t ncap = p->osc_dyn_cap ? p->osc_dyn_cap * 2u : 8192u;
    while (ncap < needed) {
        if (ncap >= TERM_PARSER_MAX_OSC52_LEN) {
            ncap = TERM_PARSER_MAX_OSC52_LEN;
            break;
        }
        ncap *= 2u;
    }
    if (ncap < needed) {
        return false;
    }
    uint8_t *nb = realloc(p->osc_dyn, ncap);
    if (!nb) {
        return false;
    }
    p->osc_dyn = nb;
    p->osc_dyn_cap = ncap;
    return true;
}

static void osc_emit_cp(TerminalParser *p, uint32_t cp)
{
    if (p->osc_truncated) {
        return;
    }
    char enc[4];
    size_t n = utf8_encode(cp, enc);

    /* Recognize OSC 52 prefix ("52;") so large clipboard writes can spill to osc_dyn. */
    if (!p->osc_is_52 && p->osc_len >= 3u &&
        p->osc_buf[0] == '5' && p->osc_buf[1] == '2' && p->osc_buf[2] == ';') {
        p->osc_is_52 = true;
    }

    size_t max_len = (p->osc_is_52 && p->callbacks.osc_dispatch != NULL)
                         ? TERM_PARSER_MAX_OSC52_LEN
                         : TERM_PARSER_MAX_STRING_LEN;
    if (p->osc_len + n > max_len) {
        p->osc_truncated = true;
        return;
    }

    if (p->osc_len + n <= TERM_PARSER_MAX_STRING_LEN) {
        memcpy(p->osc_buf + p->osc_len, enc, n);
        p->osc_len += n;
        if (!p->osc_is_52 && p->osc_len >= 3u &&
            p->osc_buf[0] == '5' && p->osc_buf[1] == '2' && p->osc_buf[2] == ';') {
            p->osc_is_52 = true;
        }
    } else {
        bool was_inline = (p->osc_len <= TERM_PARSER_MAX_STRING_LEN);
        if (!osc_ensure_dyn(p, p->osc_len + n)) {
            p->osc_truncated = true;
            return;
        }
        if (was_inline) {
            memcpy(p->osc_dyn, p->osc_buf, p->osc_len);
        }
        memcpy(p->osc_dyn + p->osc_len, enc, n);
        p->osc_len += n;
    }
}

static void osc_put_byte(TerminalParser *p, uint8_t byte)
{
    uint32_t out[2];
    size_t n = utf8_decoder_feed(&p->osc_utf8, byte, out);
    for (size_t i = 0u; i < n; i++) {
        osc_emit_cp(p, out[i]);
    }
}

static void osc_finish_dispatch(TerminalParser *p)
{
    uint32_t flushed;
    if (utf8_decoder_flush(&p->osc_utf8, &flushed) > 0u) {
        osc_emit_cp(p, flushed);
    }
    if (p->callbacks.osc_dispatch != NULL) {
        const uint8_t *buf = (p->osc_len > TERM_PARSER_MAX_STRING_LEN && p->osc_dyn != NULL)
                                 ? p->osc_dyn
                                 : p->osc_buf;
        p->callbacks.osc_dispatch(p->user, buf, p->osc_len, p->osc_truncated);
    }
    osc_start(p);
}

static void apc_start(TerminalParser *p)
{
    p->in_apc = true;
    p->apc_len = 0u;
    p->apc_truncated = false;
    p->str_len = 0u;
    p->str_truncated = false;
}

static void apc_cancel(TerminalParser *p)
{
    p->in_apc = false;
    p->apc_len = 0u;
    p->apc_truncated = false;
}

static void apc_finish_dispatch(TerminalParser *p)
{
    if (p->in_apc && p->callbacks.apc_dispatch != NULL) {
        p->callbacks.apc_dispatch(p->user, p->apc_buf, p->apc_len, p->apc_truncated);
    }
    apc_cancel(p);
}

static void dcs_unhook_if_needed(TerminalParser *p)
{
    if (p->dcs_hooked) {
        p->dcs_hooked = false;
        if (p->callbacks.dcs_unhook != NULL) {
            p->callbacks.dcs_unhook(p->user);
        }
    }
}

static bool is_c0_execute(uint8_t byte)
{
    return (byte <= 0x17u) || (byte == 0x19u) || (byte >= 0x1Cu && byte <= 0x1Fu);
}

static void handle_abort_to_ground(TerminalParser *p, uint8_t byte)
{
    if (p->state == TERM_STATE_GROUND) {
        flush_ground_utf8(p);
    }
    dcs_unhook_if_needed(p);
    osc_start(p);
    apc_cancel(p);
    p->st_source = TERM_ST_NONE;
    p->str_len = 0u;
    p->str_truncated = false;
    p->state = TERM_STATE_GROUND;
    emit_execute(p, byte);
}

static void handle_escape_entry(TerminalParser *p, TerminalStSource st_source)
{
    if (p->state == TERM_STATE_GROUND) {
        flush_ground_utf8(p);
    }
    dcs_unhook_if_needed(p);
    clear_csi(p);
    p->st_source = st_source;
    p->state = TERM_STATE_ESCAPE;
}

static void process_ground_byte(TerminalParser *p, uint8_t byte)
{
    if (is_c0_execute(byte)) {
        flush_ground_utf8(p);
        emit_execute(p, byte);
        return;
    }
    if (byte == 0x7Fu) {
        /* DEL ignored in GROUND per DEC ANSI state machine. */
        return;
    }

    /* 0x20..0x7E and ALL 0x80..0xFF bytes go through incremental UTF-8.
     * 8-bit C1 controls (0x80..0x9F) are intentionally NOT recognized. */
    uint32_t out[2];
    size_t n = utf8_decoder_feed(&p->ground_utf8, byte, out);
    for (size_t i = 0u; i < n; i++) {
        emit_print(p, out[i]);
    }
}

static void process_escape(TerminalParser *p, uint8_t byte)
{
    if (is_c0_execute(byte)) {
        p->st_source = TERM_ST_NONE;
        emit_execute(p, byte);
        return;
    }
    if (byte == 0x7Fu || byte >= 0x80u) {
        return;
    }
    if (byte >= 0x20u && byte <= 0x2Fu) {
        p->st_source = TERM_ST_NONE;
        collect_intermediate(p, byte);
        p->state = TERM_STATE_ESCAPE_INTERMEDIATE;
        return;
    }

    /* 0x30..0x7E */
    TerminalStSource src = p->st_source;
    p->st_source = TERM_ST_NONE;

    if (byte == 0x5Cu && src != TERM_ST_NONE) {
        /* 7-bit ST (ESC \) terminating OSC, DCS, SOS, PM, or APC. */
        if (src == TERM_ST_OSC) {
            osc_finish_dispatch(p);
        } else if (src == TERM_ST_SOS_PM_APC) {
            apc_finish_dispatch(p);
        }
        p->state = TERM_STATE_GROUND;
        return;
    }

    /* If we came from an OSC/string state and saw ESC + non-'\', discard it. */
    if (src == TERM_ST_OSC) {
        osc_start(p);
    } else if (src == TERM_ST_SOS_PM_APC) {
        apc_cancel(p);
    }

    switch (byte) {
    case 0x50u: /* P -> DCS */
        clear_csi(p);
        p->state = TERM_STATE_DCS_ENTRY;
        break;
    case 0x58u: /* X -> SOS */
    case 0x5Eu: /* ^ -> PM  */
        apc_cancel(p);
        p->str_len = 0u;
        p->str_truncated = false;
        p->state = TERM_STATE_SOS_PM_APC_STRING;
        break;
    case 0x5Fu: /* _ -> APC */
        apc_start(p);
        p->state = TERM_STATE_SOS_PM_APC_STRING;
        break;
    case 0x5Bu: /* [ -> CSI */
        clear_csi(p);
        p->state = TERM_STATE_CSI_ENTRY;
        break;
    case 0x5Du: /* ] -> OSC */
        osc_start(p);
        p->state = TERM_STATE_OSC_STRING;
        break;
    default:
        if (p->callbacks.esc_dispatch != NULL) {
            p->callbacks.esc_dispatch(p->user, NULL, 0u, byte);
        }
        p->state = TERM_STATE_GROUND;
        break;
    }
}

static void process_escape_intermediate(TerminalParser *p, uint8_t byte)
{
    if (is_c0_execute(byte)) {
        emit_execute(p, byte);
        return;
    }
    if (byte == 0x7Fu || byte >= 0x80u) {
        return;
    }
    if (byte >= 0x20u && byte <= 0x2Fu) {
        collect_intermediate(p, byte);
        return;
    }
    /* 0x30..0x7E */
    if (!p->intermediate_overflow && p->callbacks.esc_dispatch != NULL) {
        p->callbacks.esc_dispatch(p->user,
                                  p->csi.intermediates,
                                  p->csi.intermediate_count,
                                  byte);
    }
    p->state = TERM_STATE_GROUND;
}

static void process_csi_entry(TerminalParser *p, uint8_t byte)
{
    if (is_c0_execute(byte)) {
        emit_execute(p, byte);
        return;
    }
    if (byte == 0x7Fu || byte >= 0x80u) {
        return;
    }
    if (byte >= 0x20u && byte <= 0x2Fu) {
        collect_intermediate(p, byte);
        p->state = TERM_STATE_CSI_INTERMEDIATE;
        return;
    }
    if (byte >= 0x30u && byte <= 0x39u) {
        param_put_digit(p, byte);
        p->state = TERM_STATE_CSI_PARAM;
        return;
    }
    if (byte == 0x3Au) { /* ':' */
        param_next_subparam(p);
        p->state = TERM_STATE_CSI_PARAM;
        return;
    }
    if (byte == 0x3Bu) { /* ';' */
        param_next(p);
        p->state = TERM_STATE_CSI_PARAM;
        return;
    }
    if (byte >= 0x3Cu && byte <= 0x3Fu) { /* '<', '=', '>', '?' */
        p->csi.private_marker = byte;
        p->state = TERM_STATE_CSI_PARAM;
        return;
    }
    /* 0x40..0x7E */
    p->csi.final_byte = byte;
    if (p->callbacks.csi_dispatch != NULL) {
        p->callbacks.csi_dispatch(p->user, &p->csi);
    }
    p->state = TERM_STATE_GROUND;
}

static void process_csi_param(TerminalParser *p, uint8_t byte)
{
    if (is_c0_execute(byte)) {
        emit_execute(p, byte);
        return;
    }
    if (byte == 0x7Fu || byte >= 0x80u) {
        return;
    }
    if (byte >= 0x20u && byte <= 0x2Fu) {
        collect_intermediate(p, byte);
        p->state = TERM_STATE_CSI_INTERMEDIATE;
        return;
    }
    if (byte >= 0x30u && byte <= 0x39u) {
        param_put_digit(p, byte);
        return;
    }
    if (byte == 0x3Au) { /* ':' */
        param_next_subparam(p);
        return;
    }
    if (byte == 0x3Bu) { /* ';' */
        param_next(p);
        return;
    }
    if (byte >= 0x3Cu && byte <= 0x3Fu) {
        /* Private marker after parameters is malformed per DEC ANSI. */
        p->state = TERM_STATE_CSI_IGNORE;
        return;
    }
    /* 0x40..0x7E */
    p->csi.final_byte = byte;
    if (p->callbacks.csi_dispatch != NULL) {
        p->callbacks.csi_dispatch(p->user, &p->csi);
    }
    p->state = TERM_STATE_GROUND;
}

static void process_csi_intermediate(TerminalParser *p, uint8_t byte)
{
    if (is_c0_execute(byte)) {
        emit_execute(p, byte);
        return;
    }
    if (byte == 0x7Fu || byte >= 0x80u) {
        return;
    }
    if (byte >= 0x20u && byte <= 0x2Fu) {
        collect_intermediate(p, byte);
        return;
    }
    if (byte >= 0x30u && byte <= 0x3Fu) {
        p->state = TERM_STATE_CSI_IGNORE;
        return;
    }
    /* 0x40..0x7E */
    if (!p->intermediate_overflow) {
        p->csi.final_byte = byte;
        if (p->callbacks.csi_dispatch != NULL) {
            p->callbacks.csi_dispatch(p->user, &p->csi);
        }
    }
    p->state = TERM_STATE_GROUND;
}

static void process_csi_ignore(TerminalParser *p, uint8_t byte)
{
    if (is_c0_execute(byte)) {
        emit_execute(p, byte);
        return;
    }
    if (byte >= 0x40u && byte <= 0x7Eu) {
        p->state = TERM_STATE_GROUND;
    }
}

static void enter_dcs_passthrough(TerminalParser *p, uint8_t byte)
{
    if (p->intermediate_overflow) {
        p->state = TERM_STATE_DCS_IGNORE;
        return;
    }
    p->csi.final_byte = byte;
    p->str_len = 0u;
    p->str_truncated = false;
    p->dcs_hooked = true;
    p->state = TERM_STATE_DCS_PASSTHROUGH;
    if (p->callbacks.dcs_hook != NULL) {
        p->callbacks.dcs_hook(p->user, &p->csi);
    }
}

static void process_dcs_entry(TerminalParser *p, uint8_t byte)
{
    if (is_c0_execute(byte) || byte == 0x7Fu || byte >= 0x80u) {
        return;
    }
    if (byte >= 0x20u && byte <= 0x2Fu) {
        collect_intermediate(p, byte);
        p->state = TERM_STATE_DCS_INTERMEDIATE;
        return;
    }
    if (byte >= 0x30u && byte <= 0x39u) {
        param_put_digit(p, byte);
        p->state = TERM_STATE_DCS_PARAM;
        return;
    }
    if (byte == 0x3Au) { /* ':' */
        param_next_subparam(p);
        p->state = TERM_STATE_DCS_PARAM;
        return;
    }
    if (byte == 0x3Bu) { /* ';' */
        param_next(p);
        p->state = TERM_STATE_DCS_PARAM;
        return;
    }
    if (byte >= 0x3Cu && byte <= 0x3Fu) {
        p->csi.private_marker = byte;
        p->state = TERM_STATE_DCS_PARAM;
        return;
    }
    enter_dcs_passthrough(p, byte);
}

static void process_dcs_param(TerminalParser *p, uint8_t byte)
{
    if (is_c0_execute(byte) || byte == 0x7Fu || byte >= 0x80u) {
        return;
    }
    if (byte >= 0x20u && byte <= 0x2Fu) {
        collect_intermediate(p, byte);
        p->state = TERM_STATE_DCS_INTERMEDIATE;
        return;
    }
    if (byte >= 0x30u && byte <= 0x39u) {
        param_put_digit(p, byte);
        return;
    }
    if (byte == 0x3Au) {
        param_next_subparam(p);
        return;
    }
    if (byte == 0x3Bu) {
        param_next(p);
        return;
    }
    if (byte >= 0x3Cu && byte <= 0x3Fu) {
        p->state = TERM_STATE_DCS_IGNORE;
        return;
    }
    enter_dcs_passthrough(p, byte);
}

static void process_dcs_intermediate(TerminalParser *p, uint8_t byte)
{
    if (is_c0_execute(byte) || byte == 0x7Fu || byte >= 0x80u) {
        return;
    }
    if (byte >= 0x20u && byte <= 0x2Fu) {
        collect_intermediate(p, byte);
        return;
    }
    if (byte >= 0x30u && byte <= 0x3Fu) {
        p->state = TERM_STATE_DCS_IGNORE;
        return;
    }
    enter_dcs_passthrough(p, byte);
}

static void process_dcs_passthrough(TerminalParser *p, uint8_t byte)
{
    if (byte == 0x7Fu) {
        return;
    }
    if (p->str_len < TERM_PARSER_MAX_STRING_LEN) {
        p->str_len++;
        if (p->callbacks.dcs_put != NULL) {
            p->callbacks.dcs_put(p->user, byte);
        }
    } else {
        p->str_truncated = true;
    }
}

static void process_osc_string(TerminalParser *p, uint8_t byte)
{
    if (byte == 0x07u) {
        /* xterm BEL terminator for OSC. */
        osc_finish_dispatch(p);
        p->state = TERM_STATE_GROUND;
        return;
    }
    if (is_c0_execute(byte)) {
        /* Ignore other C0 controls inside OSC_STRING (per Paul Williams). */
        return;
    }
    /* 0x20..0x7F and ALL 0x80..0xFF bytes (UTF-8 incl. Persian) collected.
     * 8-bit C1 controls (0x80..0x9F) NEVER abort OSC_STRING. */
    osc_put_byte(p, byte);
}

static void process_sos_pm_apc_string(TerminalParser *p, uint8_t byte)
{
    if (p->in_apc && p->callbacks.apc_dispatch != NULL) {
        if (p->apc_truncated) {
            return;
        }
        if (p->apc_len >= TERM_PARSER_MAX_APC_LEN) {
            p->apc_truncated = true;
            return;
        }
        if (p->apc_len == p->apc_cap) {
            size_t ncap = p->apc_cap ? p->apc_cap * 2u : 1024u;
            if (ncap > TERM_PARSER_MAX_APC_LEN) {
                ncap = TERM_PARSER_MAX_APC_LEN;
            }
            uint8_t *nb = realloc(p->apc_buf, ncap);
            if (!nb) {
                p->apc_truncated = true;
                return;
            }
            p->apc_buf = nb;
            p->apc_cap = ncap;
        }
        p->apc_buf[p->apc_len++] = byte;
        return;
    }

    (void)byte;
    if (p->str_len < TERM_PARSER_MAX_STRING_LEN) {
        p->str_len++;
    } else {
        p->str_truncated = true;
    }
}

void terminal_parser_init(TerminalParser *p,
                          const TerminalParserCallbacks *callbacks,
                          void *user)
{
    if (p == NULL) {
        return;
    }
    memset(p, 0, sizeof(*p));
    if (callbacks != NULL) {
        p->callbacks = *callbacks;
    }
    p->user = user;
    p->state = TERM_STATE_GROUND;
}

void terminal_parser_reset(TerminalParser *p)
{
    if (p == NULL) {
        return;
    }
    p->state = TERM_STATE_GROUND;
    p->st_source = TERM_ST_NONE;
    p->dcs_hooked = false;
    clear_csi(p);
    utf8_decoder_reset(&p->ground_utf8);
    osc_start(p);
    apc_cancel(p);
    p->str_len = 0u;
    p->str_truncated = false;
}

void terminal_parser_destroy(TerminalParser *p)
{
    if (p == NULL) {
        return;
    }
    free(p->osc_dyn);
    p->osc_dyn = NULL;
    p->osc_dyn_cap = 0u;
    free(p->apc_buf);
    p->apc_buf = NULL;
    p->apc_len = 0u;
    p->apc_cap = 0u;
    p->apc_truncated = false;
    p->in_apc = false;
}

void terminal_parser_feed(TerminalParser *p, const uint8_t *data, size_t len)
{
    if (p == NULL || data == NULL || len == 0u) {
        return;
    }

    size_t i = 0u;
    while (i < len) {
        /* Hot path: scan contiguous printable ASCII runs in GROUND. */
        if (p->state == TERM_STATE_GROUND && !utf8_decoder_is_pending(&p->ground_utf8)) {
            size_t run = terminal_scan_ascii(data + i, len - i);
            if (run > 0u) {
                if (p->callbacks.print != NULL) {
                    for (size_t k = 0u; k < run; k++) {
                        p->callbacks.print(p->user, (uint32_t)data[i + k]);
                    }
                }
                i += run;
                continue;
            }
        }

        uint8_t byte = data[i++];

        /* Anywhere transitions (7-bit only; NO 8-bit C1 anywhere!). */
        if (byte == 0x18u || byte == 0x1Au) { /* CAN / SUB */
            handle_abort_to_ground(p, byte);
            continue;
        }
        if (byte == 0x1Bu) { /* ESC */
            TerminalStSource src = TERM_ST_NONE;
            if (p->state == TERM_STATE_OSC_STRING) {
                src = TERM_ST_OSC;
            } else if (p->state == TERM_STATE_DCS_ENTRY ||
                       p->state == TERM_STATE_DCS_PARAM ||
                       p->state == TERM_STATE_DCS_INTERMEDIATE ||
                       p->state == TERM_STATE_DCS_PASSTHROUGH ||
                       p->state == TERM_STATE_DCS_IGNORE) {
                src = TERM_ST_DCS;
            } else if (p->state == TERM_STATE_SOS_PM_APC_STRING) {
                src = TERM_ST_SOS_PM_APC;
            }
            handle_escape_entry(p, src);
            continue;
        }

        switch (p->state) {
        case TERM_STATE_GROUND:
            process_ground_byte(p, byte);
            break;
        case TERM_STATE_ESCAPE:
            process_escape(p, byte);
            break;
        case TERM_STATE_ESCAPE_INTERMEDIATE:
            process_escape_intermediate(p, byte);
            break;
        case TERM_STATE_CSI_ENTRY:
            process_csi_entry(p, byte);
            break;
        case TERM_STATE_CSI_PARAM:
            process_csi_param(p, byte);
            break;
        case TERM_STATE_CSI_INTERMEDIATE:
            process_csi_intermediate(p, byte);
            break;
        case TERM_STATE_CSI_IGNORE:
            process_csi_ignore(p, byte);
            break;
        case TERM_STATE_DCS_ENTRY:
            process_dcs_entry(p, byte);
            break;
        case TERM_STATE_DCS_PARAM:
            process_dcs_param(p, byte);
            break;
        case TERM_STATE_DCS_INTERMEDIATE:
            process_dcs_intermediate(p, byte);
            break;
        case TERM_STATE_DCS_PASSTHROUGH:
            process_dcs_passthrough(p, byte);
            break;
        case TERM_STATE_DCS_IGNORE:
            break;
        case TERM_STATE_OSC_STRING:
            process_osc_string(p, byte);
            break;
        case TERM_STATE_SOS_PM_APC_STRING:
            process_sos_pm_apc_string(p, byte);
            break;
        }
    }
}
