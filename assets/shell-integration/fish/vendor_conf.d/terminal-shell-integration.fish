# Shell integration for terminal (v0.6.0) - Fish shell vendor_conf.d
# Auto-loaded when <integration_dir>/fish is prepended to XDG_DATA_DIRS.
# Emits OSC 133 semantic prompt marks (A/B/C/D) and OSC 7 working directory.

if not status is-interactive
    return
end

if set -q __terminal_shell_integration_loaded
    return
end
set -g __terminal_shell_integration_loaded 1

# Load zero-config Modern CLI Toolkit BEFORE wrapping fish_prompt so Starship's
# prompt and our OSC 133;B marker compose cleanly.
if test "$TERMINAL_CLI_TOOLKIT" = "1"
    set -l __terminal_si_dir (dirname -- (dirname -- (dirname -- (status filename))))
    if test -r "$__terminal_si_dir/cli-tools.fish"
        source "$__terminal_si_dir/cli-tools.fish"
    end
end

function __terminal_si_emit_osc7
    set -l host "$hostname"
    if test -z "$host"
        set host localhost
    end
    set -l encoded (string escape --style=url -- "$PWD" | string replace -a '%2F' '/' | string replace -a '%2f' '/')
    printf '\033]7;file://%s%s\033\\' "$host" "$encoded"
end

function __terminal_si_wrap_prompt
    if set -q __terminal_si_prompt_wrapped
        return
    end
    if functions -q fish_prompt
        set -g __terminal_si_prompt_wrapped 1
        functions -c fish_prompt __terminal_si_orig_fish_prompt
        function fish_prompt
            __terminal_si_orig_fish_prompt
            printf '\033]133;B\033\\'
        end
    end
end

function __terminal_si_preexec --on-event fish_preexec
    printf '\033]133;C\033\\'
end

function __terminal_si_postexec --on-event fish_postexec
    set -l rc $status
    printf '\033]133;D;%d\033\\' "$rc"
end

function __terminal_si_prompt_event --on-event fish_prompt
    __terminal_si_wrap_prompt
    __terminal_si_emit_osc7
    printf '\033]133;A\033\\'
end

__terminal_si_wrap_prompt
