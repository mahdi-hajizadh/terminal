# Zero-config Zsh bootstrap and shell integration for terminal (v0.5.0)
# Invoked automatically via ZDOTDIR=<integration_dir>/zsh.
# Restores ZDOTDIR, sources the user's real .zshrc, and registers OSC 133/OSC 7 hooks.

if [[ -n "${TERMINAL_ORIG_ZDOTDIR+x}" ]]; then
    export ZDOTDIR="$TERMINAL_ORIG_ZDOTDIR"
    unset TERMINAL_ORIG_ZDOTDIR
else
    unset ZDOTDIR
fi

__terminal_si_user_zdotdir="${ZDOTDIR:-${HOME:-}}"
if [[ -n "$__terminal_si_user_zdotdir" && -r "${__terminal_si_user_zdotdir}/.zshrc" ]]; then
    source "${__terminal_si_user_zdotdir}/.zshrc"
fi
unset __terminal_si_user_zdotdir

# Guard against double-sourcing and non-interactive shells.
if [[ -n "${__TERMINAL_SHELL_INTEGRATION_LOADED:-}" ]]; then
    return 0
fi
if [[ ! -o interactive ]]; then
    return 0
fi
__TERMINAL_SHELL_INTEGRATION_LOADED=1

# Load zero-config Modern CLI Toolkit BEFORE registering OSC 133/OSC 7 hooks
# so Starship updates PROMPT first and our precmd emits marks + OSC 133;B after.
if [[ "${TERMINAL_CLI_TOOLKIT:-0}" == "1" ]]; then
    __terminal_si_cli_tools="${${(%):-%x}:A:h}/../cli-tools.sh"
    if [[ -r "$__terminal_si_cli_tools" ]]; then
        source "$__terminal_si_cli_tools"
    fi
    unset __terminal_si_cli_tools
fi

__terminal_si_first_prompt=1

# Percent-encode a path string without spawning subshells (LC_ALL=C byte-by-byte).
__terminal_si_urlencode() {
    local input="$1"
    local LC_ALL=C
    local ch
    local -i i len=${#input}
    __TERMINAL_SI_ENCODED=""
    for (( i = 1; i <= len; i++ )); do
        ch="${input[i]}"
        case "$ch" in
            [a-zA-Z0-9.~_:/-])
                __TERMINAL_SI_ENCODED+="$ch"
                ;;
            *)
                __TERMINAL_SI_ENCODED+="%${(l:2::0:)$(([##16]#ch))}"
                ;;
        esac
    done
}

__terminal_si_emit_osc7() {
    local host="${HOST:-localhost}"
    __terminal_si_urlencode "$PWD"
    builtin printf '\033]7;file://%s%s\033\\' "$host" "$__TERMINAL_SI_ENCODED"
}

__terminal_si_precmd() {
    local -i rc=$?
    if (( __terminal_si_first_prompt )); then
        __terminal_si_first_prompt=0
    else
        builtin printf '\033]133;D;%d\033\\' "$rc"
    fi

    __terminal_si_emit_osc7
    builtin printf '\033]133;A\033\\'

    # Re-append OSC 133;B wrapped in zsh zero-width delimiters if prompt replaced.
    local mark_b=$'%{\033]133;B\033\\%}'
    if [[ "${PROMPT:-}" != *"133;B"* ]]; then
        PROMPT="${PROMPT:-}${mark_b}"
    fi
}

__terminal_si_preexec() {
    builtin printf '\033]133;C\033\\'
}

autoload -Uz add-zsh-hook
add-zsh-hook precmd __terminal_si_precmd
add-zsh-hook preexec __terminal_si_preexec
