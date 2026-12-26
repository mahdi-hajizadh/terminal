#pragma once

#include <stdbool.h>
#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    TERM_CLI_RUN = 0,
    TERM_CLI_EXIT_OK,
    TERM_CLI_EXIT_ERR,
    TERM_CLI_LIST_THEMES,
    TERM_CLI_SHOW_CONFIG,
    TERM_CLI_VALIDATE_CONFIG,
    TERM_CLI_HELP,
    TERM_CLI_VERSION,
} TermCliAction;

typedef struct {
    TermCliAction action;
    const char *working_dir;      /* -d / --working-directory */
    const char *title;            /* -t / --title */
    const char *config_file;      /* -c / --config-file */
    const char *theme;            /* --theme */
    bool has_font_size;
    float font_size;              /* --font-size */
    bool has_opacity;
    float opacity;                /* --opacity */
    const char *const *exec_argv; /* -e / --command consumes all remaining args */
    int exec_argc;
    char error[256];
} TerminalCliOpts;

/* Parse command-line arguments into out.
 * Supports Ghostty-style +list-themes / +show-config / +validate-config aliases
 * alongside --list-themes / --show-config / --validate-config, both
 * "--flag value" and "--flag=value", -h/--help, -v/--version, -e/--command
 * (consuming all remaining args verbatim), and "--" separator.
 *
 * Returns true on success (inspect out->action). On error, returns false,
 * sets out->action = TERM_CLI_EXIT_ERR, and writes a message into out->error. */
bool cli_parse(int argc, char *const *argv, TerminalCliOpts *out);

void cli_print_help(FILE *out);
void cli_print_version(FILE *out);

#ifdef __cplusplus
}
#endif
