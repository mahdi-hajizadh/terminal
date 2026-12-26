#include "terminal/cli.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(cond)                                                          \
    do {                                                                     \
        if (!(cond)) {                                                       \
            fprintf(stderr, "CHECK failed at %s:%d: %s\n", __FILE__,         \
                    __LINE__, #cond);                                        \
            exit(1);                                                         \
        }                                                                    \
    } while (0)

static bool parse_arr(char *const *argv, int argc, TerminalCliOpts *out)
{
    return cli_parse(argc, argv, out);
}

#define PARSE(out, ...)                                                      \
    do {                                                                     \
        char *args_[] = {"terminal", __VA_ARGS__, NULL};                     \
        int nargs_ = (int)(sizeof(args_) / sizeof(args_[0])) - 1;            \
        CHECK(parse_arr(args_, nargs_, &(out)));                             \
    } while (0)

#define PARSE_FAIL(out, ...)                                                 \
    do {                                                                     \
        char *args_[] = {"terminal", __VA_ARGS__, NULL};                     \
        int nargs_ = (int)(sizeof(args_) / sizeof(args_[0])) - 1;            \
        CHECK(!parse_arr(args_, nargs_, &(out)));                            \
        CHECK((out).action == TERM_CLI_EXIT_ERR);                            \
        CHECK((out).error[0] != '\0');                                       \
    } while (0)

static void test_defaults_and_nulls(void)
{
    TerminalCliOpts opts;
    CHECK(!cli_parse(1, NULL, NULL));

    char *only_prog[] = {"terminal", NULL};
    CHECK(cli_parse(1, only_prog, &opts));
    CHECK(opts.action == TERM_CLI_RUN);
    CHECK(opts.working_dir == NULL);
    CHECK(opts.title == NULL);
    CHECK(opts.config_file == NULL);
    CHECK(opts.theme == NULL);
    CHECK(!opts.has_font_size);
    CHECK(!opts.has_opacity);
    CHECK(opts.exec_argv == NULL);
    CHECK(opts.exec_argc == 0);

    CHECK(cli_parse(0, NULL, &opts));
    CHECK(opts.action == TERM_CLI_RUN);
    printf("PASS: test_defaults_and_nulls\n");
}

static void test_short_and_long_flags(void)
{
    TerminalCliOpts opts;

    PARSE(opts,
          "-d", "/tmp/work",
          "-t", "My Term",
          "-c", "/tmp/cfg.ini",
          "--theme", "dracula",
          "--font-size", "16.5",
          "--opacity", "0.85");
    CHECK(opts.action == TERM_CLI_RUN);
    CHECK(strcmp(opts.working_dir, "/tmp/work") == 0);
    CHECK(strcmp(opts.title, "My Term") == 0);
    CHECK(strcmp(opts.config_file, "/tmp/cfg.ini") == 0);
    CHECK(strcmp(opts.theme, "dracula") == 0);
    CHECK(opts.has_font_size && fabsf(opts.font_size - 16.5f) < 1e-4f);
    CHECK(opts.has_opacity && fabsf(opts.opacity - 0.85f) < 1e-4f);

    /* --flag=value form */
    PARSE(opts,
          "--working-directory=/var/tmp",
          "--title=Equals=Title",
          "--config-file=/etc/terminal.ini",
          "--theme=tokyo-night",
          "--font-size=12",
          "--opacity=1");
    CHECK(opts.action == TERM_CLI_RUN);
    CHECK(strcmp(opts.working_dir, "/var/tmp") == 0);
    CHECK(strcmp(opts.title, "Equals=Title") == 0);
    CHECK(strcmp(opts.config_file, "/etc/terminal.ini") == 0);
    CHECK(strcmp(opts.theme, "tokyo-night") == 0);
    CHECK(opts.has_font_size && fabsf(opts.font_size - 12.0f) < 1e-4f);
    CHECK(opts.has_opacity && fabsf(opts.opacity - 1.0f) < 1e-4f);

    /* Empty title allowed */
    PARSE(opts, "--title=");
    CHECK(opts.title != NULL && opts.title[0] == '\0');

    /* Opacity 0.0 allowed at parse layer (clamped downstream) */
    PARSE(opts, "--opacity=0.0");
    CHECK(opts.has_opacity && fabsf(opts.opacity - 0.0f) < 1e-6f);

    printf("PASS: test_short_and_long_flags\n");
}

static void test_actions_and_ghostty_aliases(void)
{
    TerminalCliOpts opts;

    PARSE(opts, "-h");
    CHECK(opts.action == TERM_CLI_HELP);
    PARSE(opts, "--help");
    CHECK(opts.action == TERM_CLI_HELP);

    PARSE(opts, "-v");
    CHECK(opts.action == TERM_CLI_VERSION);
    PARSE(opts, "--version");
    CHECK(opts.action == TERM_CLI_VERSION);

    PARSE(opts, "--list-themes");
    CHECK(opts.action == TERM_CLI_LIST_THEMES);
    PARSE(opts, "+list-themes");
    CHECK(opts.action == TERM_CLI_LIST_THEMES);

    PARSE(opts, "--show-config");
    CHECK(opts.action == TERM_CLI_SHOW_CONFIG);
    PARSE(opts, "+show-config");
    CHECK(opts.action == TERM_CLI_SHOW_CONFIG);

    PARSE(opts, "--validate-config");
    CHECK(opts.action == TERM_CLI_VALIDATE_CONFIG);
    PARSE(opts, "+validate-config");
    CHECK(opts.action == TERM_CLI_VALIDATE_CONFIG);

    /* Combined with --config-file in either order */
    PARSE(opts, "+validate-config", "-c", "/tmp/my.ini");
    CHECK(opts.action == TERM_CLI_VALIDATE_CONFIG);
    CHECK(strcmp(opts.config_file, "/tmp/my.ini") == 0);

    PARSE(opts, "--config-file=/tmp/other.ini", "+show-config");
    CHECK(opts.action == TERM_CLI_SHOW_CONFIG);
    CHECK(strcmp(opts.config_file, "/tmp/other.ini") == 0);

    /* Unknown flag after +show-config still errors */
    PARSE_FAIL(opts, "+show-config", "--not-a-flag");

    printf("PASS: test_actions_and_ghostty_aliases\n");
}

static void test_exec_and_separator(void)
{
    TerminalCliOpts opts;

    /* -e consumes all remaining arguments verbatim */
    char *args1[] = {"terminal", "-d", "/tmp", "-e", "htop",
                     "--sort-key=PERCENT_CPU", "--help", "-v", "--unknown", NULL};
    CHECK(parse_arr(args1, 9, &opts));
    CHECK(opts.action == TERM_CLI_RUN);
    CHECK(strcmp(opts.working_dir, "/tmp") == 0);
    CHECK(opts.exec_argv != NULL);
    CHECK(opts.exec_argc == 5);
    CHECK(strcmp(opts.exec_argv[0], "htop") == 0);
    CHECK(strcmp(opts.exec_argv[1], "--sort-key=PERCENT_CPU") == 0);
    CHECK(strcmp(opts.exec_argv[2], "--help") == 0);
    CHECK(strcmp(opts.exec_argv[3], "-v") == 0);
    CHECK(strcmp(opts.exec_argv[4], "--unknown") == 0);
    CHECK(opts.exec_argv[5] == NULL);

    /* --command alias */
    char *args2[] = {"terminal", "--command", "/bin/echo", "-n", "hello", NULL};
    CHECK(parse_arr(args2, 5, &opts));
    CHECK(opts.action == TERM_CLI_RUN);
    CHECK(opts.exec_argc == 3);
    CHECK(strcmp(opts.exec_argv[0], "/bin/echo") == 0);
    CHECK(strcmp(opts.exec_argv[1], "-n") == 0);
    CHECK(strcmp(opts.exec_argv[2], "hello") == 0);
    CHECK(opts.exec_argv[3] == NULL);

    /* -- separator alone */
    char *args3[] = {"terminal", "--theme=nord", "--", NULL};
    CHECK(parse_arr(args3, 3, &opts));
    CHECK(opts.action == TERM_CLI_RUN);
    CHECK(strcmp(opts.theme, "nord") == 0);
    CHECK(opts.exec_argv == NULL && opts.exec_argc == 0);

    /* -- separator with command */
    char *args4[] = {"terminal", "--", "env", "--help", NULL};
    CHECK(parse_arr(args4, 4, &opts));
    CHECK(opts.action == TERM_CLI_RUN);
    CHECK(opts.exec_argc == 2);
    CHECK(strcmp(opts.exec_argv[0], "env") == 0);
    CHECK(strcmp(opts.exec_argv[1], "--help") == 0);

    /* -e with -- as command arg */
    char *args5[] = {"terminal", "-e", "--", "literal", NULL};
    CHECK(parse_arr(args5, 4, &opts));
    CHECK(opts.action == TERM_CLI_RUN);
    CHECK(opts.exec_argc == 2);
    CHECK(strcmp(opts.exec_argv[0], "--") == 0);

    printf("PASS: test_exec_and_separator\n");
}

static void test_errors_and_strict_floats(void)
{
    TerminalCliOpts opts;

    /* Missing arguments */
    PARSE_FAIL(opts, "-e");
    PARSE_FAIL(opts, "--command");
    PARSE_FAIL(opts, "-e", "");
    PARSE_FAIL(opts, "--command=echo");
    PARSE_FAIL(opts, "--", "");
    PARSE_FAIL(opts, "-d");
    PARSE_FAIL(opts, "--working-directory");
    PARSE_FAIL(opts, "--working-directory=");
    PARSE_FAIL(opts, "-t");
    PARSE_FAIL(opts, "--title");
    PARSE_FAIL(opts, "-c");
    PARSE_FAIL(opts, "--config-file=");
    PARSE_FAIL(opts, "--theme");
    PARSE_FAIL(opts, "--theme=");
    PARSE_FAIL(opts, "--font-size");
    PARSE_FAIL(opts, "--font-size=");
    PARSE_FAIL(opts, "--opacity");
    PARSE_FAIL(opts, "--opacity=");

    /* Invalid floats */
    PARSE_FAIL(opts, "--font-size", "nan");
    PARSE_FAIL(opts, "--font-size", "NaN");
    PARSE_FAIL(opts, "--font-size", "inf");
    PARSE_FAIL(opts, "--font-size", "-inf");
    PARSE_FAIL(opts, "--font-size", "abc");
    PARSE_FAIL(opts, "--font-size", "12px");
    PARSE_FAIL(opts, "--font-size", "0x1p4");
    PARSE_FAIL(opts, "--font-size", " 12");
    PARSE_FAIL(opts, "--font-size", "1e500");
    PARSE_FAIL(opts, "--font-size", "0");
    PARSE_FAIL(opts, "--font-size", "-10");
    PARSE_FAIL(opts, "--font-size=1e-50");

    PARSE_FAIL(opts, "--opacity", "nan");
    PARSE_FAIL(opts, "--opacity", "inf");
    PARSE_FAIL(opts, "--opacity", "-inf");
    PARSE_FAIL(opts, "--opacity", "0.5x");
    PARSE_FAIL(opts, "--opacity", "-0.1");
    PARSE_FAIL(opts, "--opacity", "1.5");
    PARSE_FAIL(opts, "--opacity=0x1p-1");

    /* Unknown flags and unexpected positionals */
    PARSE_FAIL(opts, "--unknown");
    PARSE_FAIL(opts, "+unknown");
    PARSE_FAIL(opts, "-z");
    PARSE_FAIL(opts, "--show-config=1");
    PARSE_FAIL(opts, "positional");

    printf("PASS: test_errors_and_strict_floats\n");
}

static void test_print_helpers(void)
{
    cli_print_help(NULL);
    cli_print_version(NULL);

    char buf[4096];
    memset(buf, 0, sizeof(buf));
    FILE *fp = fmemopen(buf, sizeof(buf) - 1, "w");
    CHECK(fp != NULL);
    cli_print_version(fp);
    CHECK(fclose(fp) == 0);
    CHECK(strstr(buf, "terminal 0.7.0") != NULL);

    memset(buf, 0, sizeof(buf));
    fp = fmemopen(buf, sizeof(buf) - 1, "w");
    CHECK(fp != NULL);
    cli_print_help(fp);
    CHECK(fclose(fp) == 0);
    CHECK(strstr(buf, "--working-directory") != NULL);
    CHECK(strstr(buf, "--command") != NULL);
    CHECK(strstr(buf, "+show-config") != NULL);
    CHECK(strstr(buf, "+validate-config") != NULL);
    CHECK(strstr(buf, "+list-themes") != NULL);

    printf("PASS: test_print_helpers\n");
}

int main(void)
{
    test_defaults_and_nulls();
    test_short_and_long_flags();
    test_actions_and_ghostty_aliases();
    test_exec_and_separator();
    test_errors_and_strict_floats();
    test_print_helpers();

    printf("ALL CLI TESTS PASSED\n");
    return 0;
}
