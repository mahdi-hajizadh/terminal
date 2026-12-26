#include "terminal/cli.h"

#include <ctype.h>
#include <errno.h>
#include <math.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

static bool set_err(TerminalCliOpts *out, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    (void)vsnprintf(out->error, sizeof(out->error), fmt, ap);
    va_end(ap);
    out->action = TERM_CLI_EXIT_ERR;
    return false;
}

static bool match_value_opt(int argc,
                            char *const *argv,
                            int *idx,
                            const char *short_opt,
                            const char *long_opt,
                            bool allow_empty,
                            const char **out_val,
                            TerminalCliOpts *out,
                            bool *out_err)
{
    const char *arg = argv[*idx];
    *out_err = false;

    if ((short_opt != NULL && strcmp(arg, short_opt) == 0) ||
        strcmp(arg, long_opt) == 0) {
        if (*idx + 1 >= argc || argv[*idx + 1] == NULL) {
            set_err(out, "missing value for %s", arg);
            *out_err = true;
            return true;
        }
        const char *val = argv[++(*idx)];
        if (!allow_empty && val[0] == '\0') {
            set_err(out, "empty value for %s", arg);
            *out_err = true;
            return true;
        }
        *out_val = val;
        return true;
    }

    size_t llen = strlen(long_opt);
    if (strncmp(arg, long_opt, llen) == 0 && arg[llen] == '=') {
        const char *val = arg + llen + 1;
        if (!allow_empty && val[0] == '\0') {
            set_err(out, "empty value for %s", long_opt);
            *out_err = true;
            return true;
        }
        *out_val = val;
        return true;
    }

    return false;
}

static bool parse_strict_float(const char *s, float *out_val)
{
    if (s == NULL || s[0] == '\0' || isspace((unsigned char)s[0])) {
        return false;
    }
    /* Reject hex float syntax (0x...) and nan/inf tokens cleanly. */
    const char *p = s;
    if (*p == '+' || *p == '-') {
        p++;
    }
    if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) {
        return false;
    }

    errno = 0;
    char *end = NULL;
    double d = strtod(s, &end);
    if (end == s || *end != '\0' || errno == ERANGE || !isfinite(d)) {
        return false;
    }
    float f = (float)d;
    if (!isfinite(f)) {
        return false;
    }
    *out_val = f;
    return true;
}

bool cli_parse(int argc, char *const *argv, TerminalCliOpts *out)
{
    if (out == NULL) {
        return false;
    }
    memset(out, 0, sizeof(*out));
    out->action = TERM_CLI_RUN;

    if (argc <= 1 || argv == NULL) {
        return true;
    }

    for (int i = 1; i < argc; i++) {
        const char *arg = argv[i];
        if (arg == NULL) {
            return set_err(out, "unexpected NULL argument at index %d", i);
        }

        if (strcmp(arg, "--") == 0) {
            if (i + 1 < argc) {
                if (argv[i + 1] == NULL || argv[i + 1][0] == '\0') {
                    return set_err(out, "empty command after --");
                }
                out->exec_argv = (const char *const *)&argv[i + 1];
                out->exec_argc = argc - (i + 1);
            }
            return true;
        }

        if (strcmp(arg, "-e") == 0 || strcmp(arg, "--command") == 0) {
            if (i + 1 >= argc || argv[i + 1] == NULL || argv[i + 1][0] == '\0') {
                return set_err(out, "missing command after %s", arg);
            }
            out->exec_argv = (const char *const *)&argv[i + 1];
            out->exec_argc = argc - (i + 1);
            return true;
        }

        if (strncmp(arg, "--command=", 10) == 0) {
            return set_err(out, "--command requires space-separated arguments: --command <cmd> [args...]");
        }

        if (strcmp(arg, "-h") == 0 || strcmp(arg, "--help") == 0) {
            out->action = TERM_CLI_HELP;
            return true;
        }
        if (strcmp(arg, "-v") == 0 || strcmp(arg, "--version") == 0) {
            out->action = TERM_CLI_VERSION;
            return true;
        }

        if (strcmp(arg, "--list-themes") == 0 || strcmp(arg, "+list-themes") == 0) {
            out->action = TERM_CLI_LIST_THEMES;
            continue;
        }
        if (strcmp(arg, "--show-config") == 0 || strcmp(arg, "+show-config") == 0) {
            out->action = TERM_CLI_SHOW_CONFIG;
            continue;
        }
        if (strcmp(arg, "--validate-config") == 0 || strcmp(arg, "+validate-config") == 0) {
            out->action = TERM_CLI_VALIDATE_CONFIG;
            continue;
        }

        const char *val = NULL;
        bool err = false;

        if (match_value_opt(argc, argv, &i, "-d", "--working-directory",
                            false, &val, out, &err)) {
            if (err) {
                return false;
            }
            out->working_dir = val;
            continue;
        }
        if (match_value_opt(argc, argv, &i, "-t", "--title",
                            true, &val, out, &err)) {
            if (err) {
                return false;
            }
            out->title = val;
            continue;
        }
        if (match_value_opt(argc, argv, &i, "-c", "--config-file",
                            false, &val, out, &err)) {
            if (err) {
                return false;
            }
            out->config_file = val;
            continue;
        }
        if (match_value_opt(argc, argv, &i, NULL, "--theme",
                            false, &val, out, &err)) {
            if (err) {
                return false;
            }
            out->theme = val;
            continue;
        }
        if (match_value_opt(argc, argv, &i, NULL, "--font-size",
                            false, &val, out, &err)) {
            if (err) {
                return false;
            }
            float fs = 0.0f;
            if (!parse_strict_float(val, &fs) || fs <= 0.0f) {
                return set_err(out, "invalid --font-size value: %s", val);
            }
            out->has_font_size = true;
            out->font_size = fs;
            continue;
        }
        if (match_value_opt(argc, argv, &i, NULL, "--opacity",
                            false, &val, out, &err)) {
            if (err) {
                return false;
            }
            float op = 0.0f;
            if (!parse_strict_float(val, &op) || op < 0.0f || op > 1.0f) {
                return set_err(out, "invalid --opacity value: %s (expected 0.0..1.0)", val);
            }
            out->has_opacity = true;
            out->opacity = op;
            continue;
        }

        if (arg[0] == '-' || arg[0] == '+') {
            return set_err(out, "unknown option: %s", arg);
        }
        return set_err(out, "unexpected argument: %s", arg);
    }

    return true;
}

void cli_print_help(FILE *out)
{
    if (out == NULL) {
        return;
    }
    fputs(
        "Usage: terminal [options] [-e <command> [args...]]\n"
        "\n"
        "Options:\n"
        "  -d, --working-directory <dir>  Set initial working directory\n"
        "  -t, --title <title>            Set initial window title\n"
        "  -c, --config-file <path>       Load configuration from file\n"
        "      --theme <name>             Override color theme preset\n"
        "      --font-size <pt>           Override font size in points\n"
        "      --opacity <0.0..1.0>       Override window background opacity\n"
        "  -e, --command <cmd> [args...]  Execute command directly (consumes remaining args)\n"
        "      --list-themes              List built-in themes (+list-themes)\n"
        "      --show-config              Print effective configuration (+show-config)\n"
        "      --validate-config          Validate configuration file (+validate-config)\n"
        "  -h, --help                     Show this help message and exit\n"
        "  -v, --version                  Print version information and exit\n"
        "\n"
        "All arguments after -e/--command or -- are passed verbatim to the child process.\n",
        out);
}

void cli_print_version(FILE *out)
{
    if (out == NULL) {
        return;
    }
    fputs("terminal 0.7.0\n", out);
}
