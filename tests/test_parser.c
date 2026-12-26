#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "terminal/parser.h"

#define CHECK(expr) do { \
    if (!(expr)) { \
        fprintf(stderr, "test_parser FAILED at line %d: %s\n", __LINE__, #expr); \
        exit(1); \
    } \
} while (0)

typedef enum {
    EV_PRINT = 1,
    EV_EXEC,
    EV_ESC,
    EV_CSI,
    EV_OSC,
    EV_DCS_HOOK,
    EV_DCS_PUT,
    EV_DCS_UNHOOK,
    EV_APC
} EventKind;

typedef struct {
    EventKind   kind;
    uint32_t    cp;
    uint8_t     byte;
    uint8_t     intermediates[TERM_PARSER_MAX_INTERMEDIATES];
    size_t      intermediate_count;
    TerminalCsi csi;
    uint8_t    *osc_data;
    size_t      osc_len;
    bool        osc_truncated;
} Event;

typedef struct {
    Event *items;
    size_t count;
    size_t cap;
} EventLog;

static void log_init(EventLog *log)
{
    memset(log, 0, sizeof(*log));
}

static void log_free(EventLog *log)
{
    for (size_t i = 0u; i < log->count; i++) {
        free(log->items[i].osc_data);
    }
    free(log->items);
    memset(log, 0, sizeof(*log));
}

static Event *log_push(EventLog *log, EventKind kind)
{
    if (log->count == log->cap) {
        size_t ncap = (log->cap == 0u) ? 64u : log->cap * 2u;
        Event *next = realloc(log->items, ncap * sizeof(*next));
        CHECK(next != NULL);
        log->items = next;
        log->cap = ncap;
    }
    Event *e = &log->items[log->count++];
    memset(e, 0, sizeof(*e));
    e->kind = kind;
    return e;
}

static void cb_print(void *user, uint32_t cp)
{
    Event *e = log_push((EventLog *)user, EV_PRINT);
    e->cp = cp;
}

static void cb_execute(void *user, uint8_t byte)
{
    Event *e = log_push((EventLog *)user, EV_EXEC);
    e->byte = byte;
}

static void cb_esc(void *user, const uint8_t *inter, size_t n, uint8_t final_byte)
{
    Event *e = log_push((EventLog *)user, EV_ESC);
    e->byte = final_byte;
    e->intermediate_count = n;
    if (n > 0u) {
        memcpy(e->intermediates, inter, n);
    }
}

static void cb_csi(void *user, const TerminalCsi *csi)
{
    Event *e = log_push((EventLog *)user, EV_CSI);
    e->csi = *csi;
}

static void cb_osc(void *user, const uint8_t *data, size_t len, bool truncated)
{
    Event *e = log_push((EventLog *)user, EV_OSC);
    e->osc_len = len;
    e->osc_truncated = truncated;
    if (len > 0u) {
        e->osc_data = malloc(len);
        CHECK(e->osc_data != NULL);
        memcpy(e->osc_data, data, len);
    }
}

static void cb_dcs_hook(void *user, const TerminalCsi *header)
{
    Event *e = log_push((EventLog *)user, EV_DCS_HOOK);
    e->csi = *header;
}

static void cb_dcs_put(void *user, uint8_t byte)
{
    Event *e = log_push((EventLog *)user, EV_DCS_PUT);
    e->byte = byte;
}

static void cb_dcs_unhook(void *user)
{
    (void)log_push((EventLog *)user, EV_DCS_UNHOOK);
}

static void cb_apc(void *user, const uint8_t *data, size_t len, bool truncated)
{
    Event *e = log_push((EventLog *)user, EV_APC);
    e->osc_len = len;
    e->osc_truncated = truncated;
    if (len > 0u) {
        e->osc_data = malloc(len);
        CHECK(e->osc_data != NULL);
        memcpy(e->osc_data, data, len);
    }
}

static const TerminalParserCallbacks TEST_CBS = {
    .print = cb_print,
    .execute = cb_execute,
    .esc_dispatch = cb_esc,
    .csi_dispatch = cb_csi,
    .osc_dispatch = cb_osc,
    .dcs_hook = cb_dcs_hook,
    .dcs_put = cb_dcs_put,
    .dcs_unhook = cb_dcs_unhook,
    .apc_dispatch = cb_apc,
};

static bool csi_equal(const TerminalCsi *a, const TerminalCsi *b)
{
    if (a->private_marker != b->private_marker ||
        a->intermediate_count != b->intermediate_count ||
        a->param_count != b->param_count ||
        a->final_byte != b->final_byte) {
        return false;
    }
    if (memcmp(a->intermediates, b->intermediates, a->intermediate_count) != 0) {
        return false;
    }
    for (size_t i = 0u; i < a->param_count; i++) {
        const TerminalCsiParam *pa = &a->params[i];
        const TerminalCsiParam *pb = &b->params[i];
        if (pa->value != pb->value || pa->present != pb->present ||
            pa->subparam_count != pb->subparam_count) {
            return false;
        }
        for (size_t j = 0u; j < pa->subparam_count; j++) {
            if (pa->subparams[j] != pb->subparams[j] ||
                pa->subparam_present[j] != pb->subparam_present[j]) {
                return false;
            }
        }
    }
    return true;
}

static void assert_logs_equal(const EventLog *a, const EventLog *b)
{
    CHECK(a->count == b->count);
    for (size_t i = 0u; i < a->count; i++) {
        const Event *ea = &a->items[i];
        const Event *eb = &b->items[i];
        CHECK(ea->kind == eb->kind);
        switch (ea->kind) {
        case EV_PRINT:
            CHECK(ea->cp == eb->cp);
            break;
        case EV_EXEC:
        case EV_DCS_PUT:
            CHECK(ea->byte == eb->byte);
            break;
        case EV_ESC:
            CHECK(ea->byte == eb->byte);
            CHECK(ea->intermediate_count == eb->intermediate_count);
            if (ea->intermediate_count > 0u) {
                CHECK(memcmp(ea->intermediates, eb->intermediates,
                             ea->intermediate_count) == 0);
            }
            break;
        case EV_CSI:
        case EV_DCS_HOOK:
            CHECK(csi_equal(&ea->csi, &eb->csi));
            break;
        case EV_OSC:
        case EV_APC:
            CHECK(ea->osc_len == eb->osc_len);
            CHECK(ea->osc_truncated == eb->osc_truncated);
            if (ea->osc_len > 0u) {
                CHECK(memcmp(ea->osc_data, eb->osc_data, ea->osc_len) == 0);
            }
            break;
        case EV_DCS_UNHOOK:
            break;
        }
    }
}

static void run_split_checks(const uint8_t *data, size_t len, EventLog *whole_out)
{
    TerminalParser p;
    EventLog whole;
    log_init(&whole);
    terminal_parser_init(&p, &TEST_CBS, &whole);
    terminal_parser_feed(&p, data, len);
    terminal_parser_destroy(&p);

    /* 1 byte at a time */
    EventLog one;
    log_init(&one);
    terminal_parser_init(&p, &TEST_CBS, &one);
    for (size_t i = 0u; i < len; i++) {
        terminal_parser_feed(&p, data + i, 1u);
    }
    terminal_parser_destroy(&p);
    assert_logs_equal(&whole, &one);
    log_free(&one);

    /* Every single 2-way split point */
    for (size_t split = 0u; split <= len; split++) {
        EventLog two;
        log_init(&two);
        terminal_parser_init(&p, &TEST_CBS, &two);
        terminal_parser_feed(&p, data, split);
        terminal_parser_feed(&p, data + split, len - split);
        terminal_parser_destroy(&p);
        assert_logs_equal(&whole, &two);
        log_free(&two);
    }

    if (whole_out != NULL) {
        *whole_out = whole;
    } else {
        log_free(&whole);
    }
}

static void test_ascii_hot_path_and_utf8_ground(void)
{
    /* Run > 16 bytes, unaligned, mixed with Persian/CJK/emoji and invalid UTF-8 */
    const uint8_t stream[] =
        "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ"
        "\xD9\x85\xD9\x86\xD9\x88\xDB\x8C" /* منوی */
        "\xE4\xB8\xAD\xE6\x96\x87"         /* 中文 */
        "\xF0\x9F\x98\x80"                 /* 😀 */
        "\xE0\x80\xAF"                     /* invalid overlong -> 3x U+FFFD */
        "end!";
    EventLog log;
    run_split_checks(stream, sizeof(stream) - 1u, &log);

    const uint32_t expected_tail[] = {
        0x0645u, 0x0646u, 0x0648u, 0x06CCu,
        0x4E2Du, 0x6587u,
        0x1F600u,
        0xFFFDu, 0xFFFDu, 0xFFFDu,
        'e', 'n', 'd', '!'
    };
    CHECK(log.count == 36u + 14u);
    for (size_t i = 0u; i < 36u; i++) {
        CHECK(log.items[i].kind == EV_PRINT);
        CHECK(log.items[i].cp == (uint32_t)stream[i]);
    }
    for (size_t i = 0u; i < 14u; i++) {
        CHECK(log.items[36u + i].kind == EV_PRINT);
        CHECK(log.items[36u + i].cp == expected_tail[i]);
    }
    log_free(&log);
}

static void test_c1_disabled_in_every_state(void)
{
    /* 1. OSC with Persian منوی (0x85, 0x86, 0x88, 0x8C) and Cyrillic М (0x9C) */
    const uint8_t osc_bel[] =
        "\x1b]0;\xD9\x85\xD9\x86\xD9\x88\xDB\x8C-\xD0\x9C-\xE4\xB8\xAD\x07";
    const uint8_t exp_title[] =
        "0;\xD9\x85\xD9\x86\xD9\x88\xDB\x8C-\xD0\x9C-\xE4\xB8\xAD";
    EventLog log;
    run_split_checks(osc_bel, sizeof(osc_bel) - 1u, &log);
    CHECK(log.count == 1u);
    CHECK(log.items[0].kind == EV_OSC);
    CHECK(!log.items[0].osc_truncated);
    CHECK(log.items[0].osc_len == sizeof(exp_title) - 1u);
    CHECK(memcmp(log.items[0].osc_data, exp_title, log.items[0].osc_len) == 0);
    log_free(&log);

    /* 2. Same OSC terminated by 7-bit ST (ESC \) */
    const uint8_t osc_st[] =
        "\x1b]2;\xD9\x85\xD9\x86\xD9\x88\xDB\x8C\x1b\\";
    run_split_checks(osc_st, sizeof(osc_st) - 1u, &log);
    CHECK(log.count == 1u);
    CHECK(log.items[0].kind == EV_OSC);
    CHECK(log.items[0].osc_len == 10u);
    CHECK(memcmp(log.items[0].osc_data, "2;\xD9\x85\xD9\x86\xD9\x88\xDB\x8C", 10u) == 0);
    log_free(&log);

    /* 3. Inject EVERY byte 0x80..0x9F into GROUND: zero EV_EXEC, zero state change */
    TerminalParser p;
    log_init(&log);
    terminal_parser_init(&p, &TEST_CBS, &log);
    for (uint32_t b = 0x80u; b <= 0x9Fu; b++) {
        uint8_t byte = (uint8_t)b;
        terminal_parser_feed(&p, &byte, 1u);
        CHECK(terminal_parser_state(&p) == TERM_STATE_GROUND);
    }
    CHECK(log.count == 32u);
    for (size_t i = 0u; i < 32u; i++) {
        CHECK(log.items[i].kind == EV_PRINT);
        CHECK(log.items[i].cp == 0xFFFDu);
    }
    log_free(&log);

    /* 4. Inject EVERY byte 0x80..0x9F into ESCAPE, CSI_PARAM, DCS_PASSTHROUGH,
     *    OSC_STRING, SOS_PM_APC_STRING: none exit the state or fire EV_EXEC. */
    uint8_t c1_all[32];
    for (size_t i = 0u; i < 32u; i++) {
        c1_all[i] = (uint8_t)(0x80u + i);
    }

    log_init(&log);
    terminal_parser_init(&p, &TEST_CBS, &log);
    terminal_parser_feed(&p, (const uint8_t *)"\x1b", 1u);
    CHECK(terminal_parser_state(&p) == TERM_STATE_ESCAPE);
    terminal_parser_feed(&p, c1_all, sizeof(c1_all));
    CHECK(terminal_parser_state(&p) == TERM_STATE_ESCAPE);
    terminal_parser_feed(&p, (const uint8_t *)"7", 1u);
    CHECK(log.count == 1u && log.items[0].kind == EV_ESC && log.items[0].byte == '7');
    log_free(&log);

    log_init(&log);
    terminal_parser_init(&p, &TEST_CBS, &log);
    terminal_parser_feed(&p, (const uint8_t *)"\x1b[12", 4u);
    CHECK(terminal_parser_state(&p) == TERM_STATE_CSI_PARAM);
    terminal_parser_feed(&p, c1_all, sizeof(c1_all));
    CHECK(terminal_parser_state(&p) == TERM_STATE_CSI_PARAM);
    terminal_parser_feed(&p, (const uint8_t *)"A", 1u);
    CHECK(log.count == 1u && log.items[0].kind == EV_CSI);
    CHECK(log.items[0].csi.params[0].value == 12u);
    CHECK(log.items[0].csi.final_byte == 'A');
    log_free(&log);

    log_init(&log);
    terminal_parser_init(&p, &TEST_CBS, &log);
    terminal_parser_feed(&p, (const uint8_t *)"\x1b]0;a", 5u);
    terminal_parser_feed(&p, c1_all, sizeof(c1_all));
    CHECK(terminal_parser_state(&p) == TERM_STATE_OSC_STRING);
    terminal_parser_feed(&p, (const uint8_t *)"b\x07", 2u);
    CHECK(log.count == 1u && log.items[0].kind == EV_OSC);
    /* '0' ';' 'a' + 32x U+FFFD (3 bytes each = 96) + 'b' = 100 bytes */
    CHECK(log.items[0].osc_len == 100u);
    CHECK(log.items[0].osc_data[0] == '0' && log.items[0].osc_data[1] == ';');
    CHECK(log.items[0].osc_data[2] == 'a');
    CHECK(log.items[0].osc_data[99] == 'b');
    log_free(&log);

    log_init(&log);
    terminal_parser_init(&p, &TEST_CBS, &log);
    terminal_parser_feed(&p, (const uint8_t *)"\x1bPq", 3u);
    CHECK(terminal_parser_state(&p) == TERM_STATE_DCS_PASSTHROUGH);
    terminal_parser_feed(&p, c1_all, sizeof(c1_all));
    CHECK(terminal_parser_state(&p) == TERM_STATE_DCS_PASSTHROUGH);
    terminal_parser_feed(&p, (const uint8_t *)"\x1b\\", 2u);
    CHECK(terminal_parser_state(&p) == TERM_STATE_GROUND);
    CHECK(log.items[0].kind == EV_DCS_HOOK);
    CHECK(log.items[log.count - 1u].kind == EV_DCS_UNHOOK);
    log_free(&log);

    log_init(&log);
    terminal_parser_init(&p, &TEST_CBS, &log);
    terminal_parser_feed(&p, (const uint8_t *)"\x1b_apc", 5u);
    CHECK(terminal_parser_state(&p) == TERM_STATE_SOS_PM_APC_STRING);
    terminal_parser_feed(&p, c1_all, sizeof(c1_all));
    CHECK(terminal_parser_state(&p) == TERM_STATE_SOS_PM_APC_STRING);
    terminal_parser_feed(&p, (const uint8_t *)"\x1b\\OK", 4u);
    CHECK(log.count == 3u && log.items[0].kind == EV_APC &&
          log.items[1].cp == 'O' && log.items[2].cp == 'K');
    terminal_parser_destroy(&p);
    log_free(&log);
}

static void test_csi_params_subparams_and_clamping(void)
{
    /* Colon sub-parameters: 38:2::10:20:30;1;38:5:200 */
    const uint8_t seq1[] = "\x1b[38:2::10:20:30;1;38:5:200m";
    EventLog log;
    run_split_checks(seq1, sizeof(seq1) - 1u, &log);
    CHECK(log.count == 1u);
    const TerminalCsi *c = &log.items[0].csi;
    CHECK(c->final_byte == 'm');
    CHECK(c->param_count == 3u);
    CHECK(c->params[0].value == 38u && c->params[0].present);
    CHECK(c->params[0].subparam_count == 5u);
    CHECK(c->params[0].subparams[0] == 2u && c->params[0].subparam_present[0]);
    CHECK(c->params[0].subparams[1] == 0u && !c->params[0].subparam_present[1]);
    CHECK(c->params[0].subparams[2] == 10u && c->params[0].subparam_present[2]);
    CHECK(c->params[0].subparams[3] == 20u && c->params[0].subparam_present[3]);
    CHECK(c->params[0].subparams[4] == 30u && c->params[0].subparam_present[4]);
    CHECK(c->params[1].value == 1u && c->params[1].subparam_count == 0u);
    CHECK(c->params[2].value == 38u && c->params[2].subparam_count == 2u);
    CHECK(c->params[2].subparams[0] == 5u);
    CHECK(c->params[2].subparams[1] == 200u);
    log_free(&log);

    /* Excess sub-params do NOT desync subsequent ';' parameter */
    const uint8_t seq2[] = "\x1b[1:2:3:4:5:6:7:8:9:10:11:999999;42m";
    run_split_checks(seq2, sizeof(seq2) - 1u, &log);
    CHECK(log.count == 1u);
    c = &log.items[0].csi;
    CHECK(c->param_count == 2u);
    CHECK(c->params[0].value == 1u);
    CHECK(c->params[0].subparam_count == TERM_PARSER_MAX_SUBPARAMS);
    CHECK(c->params[0].subparams[0] == 2u);
    CHECK(c->params[0].subparams[7] == 9u);
    CHECK(c->params[1].value == 42u && c->params[1].present);
    log_free(&log);

    /* Clamping & max 16 parameters */
    const uint8_t seq3[] =
        "\x1b[999999999999;2;3;4;5;6;7;8;9;10;11;12;13;14;15;16;17;18H";
    run_split_checks(seq3, sizeof(seq3) - 1u, &log);
    CHECK(log.count == 1u);
    c = &log.items[0].csi;
    CHECK(c->final_byte == 'H');
    CHECK(c->param_count == 16u);
    CHECK(c->params[0].value == 65535u);
    CHECK(c->params[15].value == 16u);
    log_free(&log);

    /* Empty CSI & private marker & intermediate */
    const uint8_t seq4[] = "\x1b[m\x1b[?2004h\x1b[2 q\x1b[;5H";
    run_split_checks(seq4, sizeof(seq4) - 1u, &log);
    CHECK(log.count == 4u);
    CHECK(log.items[0].csi.param_count == 0u && log.items[0].csi.final_byte == 'm');
    CHECK(log.items[1].csi.private_marker == '?' && log.items[1].csi.params[0].value == 2004u);
    CHECK(log.items[2].csi.intermediate_count == 1u &&
          log.items[2].csi.intermediates[0] == ' ' &&
          log.items[2].csi.final_byte == 'q');
    CHECK(log.items[3].csi.param_count == 2u &&
          !log.items[3].csi.params[0].present &&
          log.items[3].csi.params[1].value == 5u);
    log_free(&log);

    /* Malformed CSI (private marker after digit) ignored, followed by text */
    const uint8_t seq5[] = "\x1b[1?2mOK";
    run_split_checks(seq5, sizeof(seq5) - 1u, &log);
    CHECK(log.count == 2u);
    CHECK(log.items[0].kind == EV_PRINT && log.items[0].cp == 'O');
    CHECK(log.items[1].kind == EV_PRINT && log.items[1].cp == 'K');
    log_free(&log);
}

static void test_c0_inside_csi(void)
{
    /* C0 inside CSI executes immediately without breaking CSI */
    const uint8_t seq1[] = "\x1b[1\b;\x07" "31mHi";
    EventLog log;
    run_split_checks(seq1, sizeof(seq1) - 1u, &log);
    CHECK(log.count == 5u);
    CHECK(log.items[0].kind == EV_EXEC && log.items[0].byte == '\b');
    CHECK(log.items[1].kind == EV_EXEC && log.items[1].byte == '\x07');
    CHECK(log.items[2].kind == EV_CSI && log.items[2].csi.param_count == 2u &&
          log.items[2].csi.params[0].value == 1u &&
          log.items[2].csi.params[1].value == 31u);
    CHECK(log.items[3].kind == EV_PRINT && log.items[3].cp == 'H');
    CHECK(log.items[4].kind == EV_PRINT && log.items[4].cp == 'i');
    log_free(&log);
}

static void test_can_sub_exact_events(void)
{
    const uint8_t seq[] =
        "\x1b[31\x18" "A"
        "\x1b]0;aborted\x1a" "B"
        "\x1bPqxy\x18" "C"
        "\x1b_apc\x1a" "D";
    EventLog log;
    run_split_checks(seq, sizeof(seq) - 1u, &log);
    /* 0: EXEC 0x18, 1: 'A', 2: EXEC 0x1A, 3: 'B',
     * 4: DCS_HOOK, 5: PUT 'x', 6: PUT 'y', 7: DCS_UNHOOK, 8: EXEC 0x18, 9: 'C',
     * 10: EXEC 0x1A, 11: 'D' */
    CHECK(log.count == 12u);
    CHECK(log.items[7].kind == EV_DCS_UNHOOK);
    CHECK(log.items[8].kind == EV_EXEC && log.items[8].byte == 0x18u);
    CHECK(log.items[9].kind == EV_PRINT && log.items[9].cp == 'C');
    CHECK(log.items[10].kind == EV_EXEC && log.items[10].byte == 0x1Au);
    CHECK(log.items[11].kind == EV_PRINT && log.items[11].cp == 'D');
    log_free(&log);
}

static void test_oversized_strings_and_bel_rules(void)
{
    /* Exact max OSC payload (4096 bytes) -> not truncated */
    size_t big_cap = TERM_PARSER_MAX_STRING_LEN + 2048u;
    uint8_t *buf = malloc(big_cap);
    CHECK(buf != NULL);
    buf[0] = 0x1Bu;
    buf[1] = ']';
    memset(buf + 2u, 'X', TERM_PARSER_MAX_STRING_LEN);
    buf[2u + TERM_PARSER_MAX_STRING_LEN] = 0x07u;
    buf[3u + TERM_PARSER_MAX_STRING_LEN] = '!';

    TerminalParser p;
    EventLog log;
    log_init(&log);
    terminal_parser_init(&p, &TEST_CBS, &log);
    terminal_parser_feed(&p, buf, 4u + TERM_PARSER_MAX_STRING_LEN);
    CHECK(log.count == 2u);
    CHECK(log.items[0].kind == EV_OSC);
    CHECK(log.items[0].osc_len == TERM_PARSER_MAX_STRING_LEN);
    CHECK(!log.items[0].osc_truncated);
    CHECK(log.items[1].kind == EV_PRINT && log.items[1].cp == '!');
    log_free(&log);

    /* Oversized OSC (4095 'A' + 2-byte Persian م) -> truncated without splitting UTF-8 */
    buf[0] = 0x1Bu;
    buf[1] = ']';
    memset(buf + 2u, 'A', TERM_PARSER_MAX_STRING_LEN - 1u);
    buf[2u + TERM_PARSER_MAX_STRING_LEN - 1u] = 0xD9u;
    buf[2u + TERM_PARSER_MAX_STRING_LEN] = 0x85u;
    buf[2u + TERM_PARSER_MAX_STRING_LEN + 1u] = 0x07u;
    buf[2u + TERM_PARSER_MAX_STRING_LEN + 2u] = 'Z';

    log_init(&log);
    terminal_parser_init(&p, &TEST_CBS, &log);
    terminal_parser_feed(&p, buf, TERM_PARSER_MAX_STRING_LEN + 5u);
    CHECK(log.count == 2u);
    CHECK(log.items[0].kind == EV_OSC);
    CHECK(log.items[0].osc_truncated);
    CHECK(log.items[0].osc_len == TERM_PARSER_MAX_STRING_LEN - 1u);
    CHECK(log.items[1].kind == EV_PRINT && log.items[1].cp == 'Z');
    log_free(&log);

    /* Oversized DCS, APC, PM, SOS consumed cleanly up to ST; BEL does NOT end them */
    const uint8_t prefixes[] = {'P', '_', '^', 'X'};
    for (size_t pi = 0u; pi < sizeof(prefixes); pi++) {
        size_t pos = 0u;
        buf[pos++] = 0x1Bu;
        buf[pos++] = prefixes[pi];
        memset(buf + pos, 'q', TERM_PARSER_MAX_STRING_LEN + 100u);
        buf[pos + 10u] = 0x07u; /* BEL must NOT terminate DCS/APC/PM/SOS */
        pos += TERM_PARSER_MAX_STRING_LEN + 100u;
        buf[pos++] = 0x1Bu;
        buf[pos++] = '\\';
        buf[pos++] = 'O';
        buf[pos++] = 'K';

        log_init(&log);
        terminal_parser_init(&p, &TEST_CBS, &log);
        terminal_parser_feed(&p, buf, pos);
        if (prefixes[pi] == 'P') {
            CHECK(log.items[0].kind == EV_DCS_HOOK);
            size_t puts = 0u;
            for (size_t i = 0u; i < log.count; i++) {
                if (log.items[i].kind == EV_DCS_PUT) {
                    puts++;
                }
            }
            CHECK(puts == TERM_PARSER_MAX_STRING_LEN);
            CHECK(log.items[log.count - 3u].kind == EV_DCS_UNHOOK);
        } else if (prefixes[pi] == '_') {
            CHECK(log.items[0].kind == EV_APC);
            CHECK(!log.items[0].osc_truncated);
            CHECK(log.items[0].osc_len == TERM_PARSER_MAX_STRING_LEN + 100u);
        }
        terminal_parser_destroy(&p);
        CHECK(log.items[log.count - 2u].kind == EV_PRINT &&
              log.items[log.count - 2u].cp == 'O');
        CHECK(log.items[log.count - 1u].kind == EV_PRINT &&
              log.items[log.count - 1u].cp == 'K');
        log_free(&log);
    }

    free(buf);
}

static void test_osc_edge_cases_and_null_callbacks(void)
{
    /* ESC + non-'\' inside OSC discards stale OSC and handles new ESC sequence */
    const uint8_t seq1[] = "\x1b]0;stale\x1b[31mHi";
    EventLog log;
    run_split_checks(seq1, sizeof(seq1) - 1u, &log);
    CHECK(log.count == 3u);
    CHECK(log.items[0].kind == EV_CSI && log.items[0].csi.params[0].value == 31u);
    CHECK(log.items[1].kind == EV_PRINT && log.items[1].cp == 'H');
    CHECK(log.items[2].kind == EV_PRINT && log.items[2].cp == 'i');
    log_free(&log);

    /* ESC ESC \ inside OSC must NOT dispatch stale OSC */
    const uint8_t seq2[] = "\x1b]0;stale\x1b\x1b\\Hi";
    run_split_checks(seq2, sizeof(seq2) - 1u, &log);
    CHECK(log.count == 3u);
    CHECK(log.items[0].kind == EV_ESC && log.items[0].byte == '\\');
    CHECK(log.items[1].kind == EV_PRINT && log.items[1].cp == 'H');
    CHECK(log.items[2].kind == EV_PRINT && log.items[2].cp == 'i');
    log_free(&log);

    /* Truncated UTF-8 in GROUND flushed before newline / ESC */
    const uint8_t seq3[] = {'A', 0xD9u, '\n', 0xE2u, 0x82u, 0x1Bu, '7', 'B'};
    run_split_checks(seq3, sizeof(seq3), &log);
    CHECK(log.count == 6u);
    CHECK(log.items[0].kind == EV_PRINT && log.items[0].cp == 'A');
    CHECK(log.items[1].kind == EV_PRINT && log.items[1].cp == 0xFFFDu);
    CHECK(log.items[2].kind == EV_EXEC && log.items[2].byte == '\n');
    CHECK(log.items[3].kind == EV_PRINT && log.items[3].cp == 0xFFFDu);
    CHECK(log.items[4].kind == EV_ESC && log.items[4].byte == '7');
    CHECK(log.items[5].kind == EV_PRINT && log.items[5].cp == 'B');
    log_free(&log);

    /* NULL callbacks and NULL/0 feed must not crash */
    TerminalParser p;
    terminal_parser_init(&p, NULL, NULL);
    terminal_parser_feed(&p, NULL, 0u);
    terminal_parser_feed(&p, seq1, sizeof(seq1) - 1u);
    terminal_parser_reset(&p);
    CHECK(terminal_parser_state(&p) == TERM_STATE_GROUND);

    /* Invalid UTF-8 inside OSC becomes U+FFFD */
    const uint8_t seq4[] = "\x1b]0;a\xC0\xAF\xD9\x07";
    run_split_checks(seq4, sizeof(seq4) - 1u, &log);
    CHECK(log.count == 1u && log.items[0].kind == EV_OSC);
    /* '0' ';' 'a' + 3x U+FFFD (9 bytes) = 12 bytes */
    CHECK(log.items[0].osc_len == 12u);
    CHECK(memcmp(log.items[0].osc_data, "0;a", 3u) == 0);
    CHECK(memcmp(log.items[0].osc_data + 3u, "\xEF\xBF\xBD\xEF\xBF\xBD\xEF\xBF\xBD", 9u) == 0);
    log_free(&log);
}

static void test_v02_sequences(void)
{
    EventLog log;

    /* DECSCUSR, DECSTR, DECALN, HTS, TBC, CHT, CBT, HPA, HPR, VPR, DA2, XTVERSION */
    const uint8_t seq1[] =
        "\x1b[5 q"
        "\x1b[!p"
        "\x1b#8"
        "\x1bH"
        "\x1b[3g"
        "\x1b[2I"
        "\x1b[3Z"
        "\x1b[10`"
        "\x1b[4a"
        "\x1b[2e"
        "\x1b[>c"
        "\x1b[>0q";
    run_split_checks(seq1, sizeof(seq1) - 1u, &log);
    CHECK(log.count == 12u);

    /* DECSCUSR */
    CHECK(log.items[0].kind == EV_CSI &&
          log.items[0].csi.intermediate_count == 1u &&
          log.items[0].csi.intermediates[0] == ' ' &&
          log.items[0].csi.final_byte == 'q' &&
          log.items[0].csi.params[0].value == 5u);
    /* DECSTR */
    CHECK(log.items[1].kind == EV_CSI &&
          log.items[1].csi.intermediate_count == 1u &&
          log.items[1].csi.intermediates[0] == '!' &&
          log.items[1].csi.final_byte == 'p');
    /* DECALN */
    CHECK(log.items[2].kind == EV_ESC &&
          log.items[2].intermediate_count == 1u &&
          log.items[2].intermediates[0] == '#' &&
          log.items[2].byte == '8');
    /* HTS */
    CHECK(log.items[3].kind == EV_ESC &&
          log.items[3].intermediate_count == 0u &&
          log.items[3].byte == 'H');
    /* TBC */
    CHECK(log.items[4].kind == EV_CSI &&
          log.items[4].csi.final_byte == 'g' &&
          log.items[4].csi.params[0].value == 3u);
    /* CHT / CBT */
    CHECK(log.items[5].kind == EV_CSI &&
          log.items[5].csi.final_byte == 'I' &&
          log.items[5].csi.params[0].value == 2u);
    CHECK(log.items[6].kind == EV_CSI &&
          log.items[6].csi.final_byte == 'Z' &&
          log.items[6].csi.params[0].value == 3u);
    /* HPA / HPR / VPR */
    CHECK(log.items[7].kind == EV_CSI &&
          log.items[7].csi.final_byte == '`' &&
          log.items[7].csi.params[0].value == 10u);
    CHECK(log.items[8].kind == EV_CSI &&
          log.items[8].csi.final_byte == 'a' &&
          log.items[8].csi.params[0].value == 4u);
    CHECK(log.items[9].kind == EV_CSI &&
          log.items[9].csi.final_byte == 'e' &&
          log.items[9].csi.params[0].value == 2u);
    /* DA2 / XTVERSION */
    CHECK(log.items[10].kind == EV_CSI &&
          log.items[10].csi.private_marker == '>' &&
          log.items[10].csi.final_byte == 'c');
    CHECK(log.items[11].kind == EV_CSI &&
          log.items[11].csi.private_marker == '>' &&
          log.items[11].csi.final_byte == 'q' &&
          log.items[11].csi.params[0].value == 0u);
    log_free(&log);

    /* Mouse, focus, sync-output modes & SGR extras */
    const uint8_t seq2[] =
        "\x1b[?9;1000;1002;1003;1006;1004;2026h"
        "\x1b[2;3;5;8;9;22;23;25;28;29m"
        "\x1b[?2026l";
    run_split_checks(seq2, sizeof(seq2) - 1u, &log);
    CHECK(log.count == 3u);
    CHECK(log.items[0].csi.private_marker == '?' &&
          log.items[0].csi.param_count == 7u &&
          log.items[0].csi.final_byte == 'h');
    CHECK(log.items[1].csi.param_count == 10u &&
          log.items[1].csi.final_byte == 'm');
    CHECK(log.items[2].csi.private_marker == '?' &&
          log.items[2].csi.params[0].value == 2026u &&
          log.items[2].csi.final_byte == 'l');
    log_free(&log);
}

static void test_v04_apc_and_large_osc52(void)
{
    EventLog log;
    const uint8_t apc[] = "\x1b_Gi=1,a=q,f=32;AAAA\x1b\\";
    run_split_checks(apc, sizeof(apc) - 1u, &log);
    CHECK(log.count == 1u);
    CHECK(log.items[0].kind == EV_APC);
    CHECK(!log.items[0].osc_truncated);
    CHECK(log.items[0].osc_len == 18u);
    CHECK(memcmp(log.items[0].osc_data, "Gi=1,a=q,f=32;AAAA", 18u) == 0);
    log_free(&log);

    /* OSC 52 spilling past 4096 bytes into dynamic buffer */
    size_t b64_len = 6000u;
    size_t total = 7u + b64_len + 1u;
    uint8_t *buf = malloc(total);
    CHECK(buf != NULL);
    memcpy(buf, "\x1b]52;c;", 7u);
    memset(buf + 7u, 'A', b64_len);
    buf[7u + b64_len] = 0x07u;

    TerminalParser p;
    log_init(&log);
    terminal_parser_init(&p, &TEST_CBS, &log);
    terminal_parser_feed(&p, buf, total);
    terminal_parser_destroy(&p);
    CHECK(log.count == 1u);
    CHECK(log.items[0].kind == EV_OSC);
    CHECK(!log.items[0].osc_truncated);
    CHECK(log.items[0].osc_len == 5u + b64_len);
    CHECK(memcmp(log.items[0].osc_data, "52;c;", 5u) == 0);
    log_free(&log);
    free(buf);
}

static void test_v05_sequences(void)
{
    EventLog log;

    /* DECRQM (private & ANSI), CSI 18 t, OSC 7, OSC 4 */
    const uint8_t seq[] =
        "\x1b[?2004$p"
        "\x1b[4$p"
        "\x1b[?1006$p"
        "\x1b[18t"
        "\x1b]7;file://host/home/user/%D8%B3%D9%84%D8%A7%D9%85%20world\x07"
        "\x1b]4;1;?\x1b\\";
    run_split_checks(seq, sizeof(seq) - 1u, &log);
    CHECK(log.count == 6u);

    CHECK(log.items[0].kind == EV_CSI &&
          log.items[0].csi.private_marker == '?' &&
          log.items[0].csi.intermediate_count == 1u &&
          log.items[0].csi.intermediates[0] == '$' &&
          log.items[0].csi.final_byte == 'p' &&
          log.items[0].csi.params[0].value == 2004u);
    CHECK(log.items[1].kind == EV_CSI &&
          log.items[1].csi.private_marker == 0 &&
          log.items[1].csi.intermediate_count == 1u &&
          log.items[1].csi.intermediates[0] == '$' &&
          log.items[1].csi.final_byte == 'p' &&
          log.items[1].csi.params[0].value == 4u);
    CHECK(log.items[2].kind == EV_CSI &&
          log.items[2].csi.private_marker == '?' &&
          log.items[2].csi.intermediate_count == 1u &&
          log.items[2].csi.intermediates[0] == '$' &&
          log.items[2].csi.final_byte == 'p' &&
          log.items[2].csi.params[0].value == 1006u);
    CHECK(log.items[3].kind == EV_CSI &&
          log.items[3].csi.private_marker == 0 &&
          log.items[3].csi.intermediate_count == 0u &&
          log.items[3].csi.final_byte == 't' &&
          log.items[3].csi.params[0].value == 18u);
    CHECK(log.items[4].kind == EV_OSC && !log.items[4].osc_truncated &&
          log.items[4].osc_len > 2u &&
          memcmp(log.items[4].osc_data, "7;file://host/", 14u) == 0);
    CHECK(log.items[5].kind == EV_OSC && !log.items[5].osc_truncated &&
          log.items[5].osc_len == 5u &&
          memcmp(log.items[5].osc_data, "4;1;?", 5u) == 0);
    log_free(&log);
}

static void test_v06_sequences(void)
{
    EventLog log;

    /* DCS + q (XTGETTCAP), CSI ? 2027 h/l/$p, CSI ? 69 h/l/$p,
     * CSI 2;10 s (DECSLRM), OSC 9, OSC 9;4, OSC 777 */
    const uint8_t seq[] =
        "\x1bP+q544e;524742\x1b\\"
        "\x1b[?2027h"
        "\x1b[?2027$p"
        "\x1b[?69h"
        "\x1b[2;10s"
        "\x1b]9;4;1;42\x07"
        "\x1b]9;hello\x07"
        "\x1b]777;notify;Title;Body\x1b\\";
    run_split_checks(seq, sizeof(seq) - 1u, &log);

    /* Find DCS hook + puts + unhook */
    CHECK(log.items[0].kind == EV_DCS_HOOK &&
          log.items[0].csi.private_marker == 0 &&
          log.items[0].csi.param_count == 0u &&
          log.items[0].csi.intermediate_count == 1u &&
          log.items[0].csi.intermediates[0] == '+' &&
          log.items[0].csi.final_byte == 'q');
    size_t puts = 0u;
    size_t idx = 1u;
    while (idx < log.count && log.items[idx].kind == EV_DCS_PUT) {
        puts++;
        idx++;
    }
    CHECK(puts == 11u); /* "544e;524742" */
    CHECK(idx < log.count && log.items[idx].kind == EV_DCS_UNHOOK);
    idx++;

    CHECK(log.items[idx].kind == EV_CSI &&
          log.items[idx].csi.private_marker == '?' &&
          log.items[idx].csi.params[0].value == 2027u &&
          log.items[idx].csi.final_byte == 'h');
    idx++;
    CHECK(log.items[idx].kind == EV_CSI &&
          log.items[idx].csi.private_marker == '?' &&
          log.items[idx].csi.intermediate_count == 1u &&
          log.items[idx].csi.intermediates[0] == '$' &&
          log.items[idx].csi.final_byte == 'p' &&
          log.items[idx].csi.params[0].value == 2027u);
    idx++;
    CHECK(log.items[idx].kind == EV_CSI &&
          log.items[idx].csi.private_marker == '?' &&
          log.items[idx].csi.params[0].value == 69u &&
          log.items[idx].csi.final_byte == 'h');
    idx++;
    CHECK(log.items[idx].kind == EV_CSI &&
          log.items[idx].csi.param_count == 2u &&
          log.items[idx].csi.params[0].value == 2u &&
          log.items[idx].csi.params[1].value == 10u &&
          log.items[idx].csi.final_byte == 's');
    idx++;
    CHECK(log.items[idx].kind == EV_OSC && log.items[idx].osc_len == 8u &&
          memcmp(log.items[idx].osc_data, "9;4;1;42", 8u) == 0);
    idx++;
    CHECK(log.items[idx].kind == EV_OSC && log.items[idx].osc_len == 7u &&
          memcmp(log.items[idx].osc_data, "9;hello", 7u) == 0);
    idx++;
    CHECK(log.items[idx].kind == EV_OSC && log.items[idx].osc_len == 21u &&
          memcmp(log.items[idx].osc_data, "777;notify;Title;Body", 21u) == 0);
    CHECK(idx + 1u == log.count);
    log_free(&log);
}

int main(void)
{
    test_ascii_hot_path_and_utf8_ground();
    test_c1_disabled_in_every_state();
    test_csi_params_subparams_and_clamping();
    test_c0_inside_csi();
    test_can_sub_exact_events();
    test_oversized_strings_and_bel_rules();
    test_osc_edge_cases_and_null_callbacks();
    test_v02_sequences();
    test_v04_apc_and_large_osc52();
    test_v05_sequences();
    test_v06_sequences();
    printf("test_parser: all tests passed\n");
    return 0;
}
