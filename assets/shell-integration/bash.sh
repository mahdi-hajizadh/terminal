# Shell integration for terminal (v0.5.0)
# Emits OSC 133 semantic prompt marks (A/B/C/D) and OSC 7 working directory.
# Automatically loaded via bash-init.sh, or manually source from ~/.bashrc:
#   source /usr/share/terminal/shell-integration/bash.sh

# Guard against double-sourcing and non-interactive shells.
if [[ -n "${__TERMINAL_SHELL_INTEGRATION_LOADED:-}" ]]; then
    return 0
fi
case "$-" in
    *i*) ;;
    *) return 0 ;;
esac
__TERMINAL_SHELL_INTEGRATION_LOADED=1

# Load zero-config Modern CLI Toolkit BEFORE wrapping PROMPT_COMMAND/PS1/DEBUG
# so Starship's prompt and our OSC 133/OSC 7 hooks compose cleanly.
if [[ "${TERMINAL_CLI_TOOLKIT:-0}" == "1" ]]; then
    __terminal_si_self="${BASH_SOURCE[0]:-$0}"
    case "$__terminal_si_self" in
        /*) __terminal_si_dir="${__terminal_si_self%/*}" ;;
        */*) __terminal_si_dir="${PWD}/${__terminal_si_self%/*}" ;;
        *) __terminal_si_dir="$PWD" ;;
    esac
    if [[ -r "${__terminal_si_dir}/cli-tools.sh" ]]; then
        source "${__terminal_si_dir}/cli-tools.sh"
    fi
    unset __terminal_si_self __terminal_si_dir
fi

__terminal_si_executing=0
__terminal_si_in_prompt=0
__terminal_si_first_prompt=1
__terminal_si_last_rc=0

# Percent-encode a path string without spawning subshells.
__terminal_si_urlencode() {
    local input="$1"
    local len="${#input}"
    local i ch hex
    local LC_ALL=C
    __TERMINAL_SI_ENCODED=""
    for ((i = 0; i < len; i++)); do
        ch="${input:i:1}"
        case "$ch" in
            [a-zA-Z0-9.~_:/-])
                __TERMINAL_SI_ENCODED+="$ch"
                ;;
            *)
                printf -v hex '%%%02X' "'$ch"
                __TERMINAL_SI_ENCODED+="$hex"
                ;;
        esac
    done
}

# Emit OSC 7 with current working directory (file://$HOSTNAME/$PWD).
__terminal_si_emit_osc7() {
    local host="${HOSTNAME:-}"
    if [[ -z "$host" ]]; then
        host="localhost"
    fi
    __terminal_si_urlencode "$PWD"
    printf '\033]7;file://%s%s\033\\' "$host" "$__TERMINAL_SI_ENCODED"
}

# Runs FIRST in PROMPT_COMMAND to capture the user command's $? before any
# user PROMPT_COMMAND entries run, and suppresses DEBUG trap OSC 133;C.
# Returns the captured exit code so Starship and user hooks still see real $?.
__terminal_si_precmd() {
    __terminal_si_last_rc=$?
    __terminal_si_in_prompt=1
    return "$__terminal_si_last_rc"
}

# Runs LAST in PROMPT_COMMAND: emits OSC 133;D, OSC 7, and OSC 133;A, and
# ensures PS1 ends with OSC 133;B wrapped in readline \[...\].
__terminal_si_prompt_command() {
    if ((__terminal_si_first_prompt)); then
        __terminal_si_first_prompt=0
    else
        printf '\033]133;D;%d\033\\' "$__terminal_si_last_rc"
    fi

    __terminal_si_emit_osc7
    printf '\033]133;A\033\\'

    # Re-append OSC 133;B if user/theme replaced PS1.
    local mark_b='\[\e]133;B\e\\\]'
    if [[ "${PS1:-}" != *"133;B"* ]]; then
        PS1="${PS1:-}${mark_b}"
    fi

    __terminal_si_in_prompt=0
    __terminal_si_executing=0
}

# Save any pre-existing DEBUG trap so we preserve user hooks.
__terminal_si_prev_debug_trap=""
__terminal_si_capture_debug_trap() {
    local existing
    existing="$(trap -p DEBUG)"
    if [[ -n "$existing" ]]; then
        # Format is: trap -- '<cmd>' DEBUG
        existing="${existing#trap -- \'}"
        existing="${existing%\' DEBUG}"
        __terminal_si_prev_debug_trap="$existing"
    fi
}

# DEBUG trap: fires right before each user command executes (emits OSC 133;C).
__terminal_si_debug_trap() {
    # Skip internal prompt hooks and chained commands after C already fired.
    if ((${__terminal_si_in_prompt:-0})); then
        return 0
    fi
    case "${BASH_COMMAND:-}" in
        __terminal_si_precmd*|__terminal_si_prompt_command*|__terminal_si_debug_trap*)
            return 0
            ;;
    esac
    if [[ "${__terminal_si_executing:-0}" == "0" ]]; then
        __terminal_si_executing=1
        printf '\033]133;C\033\\'
    fi
    if [[ -n "${__terminal_si_prev_debug_trap:-}" ]]; then
        eval "$__terminal_si_prev_debug_trap"
    fi
}

# Preserve existing PROMPT_COMMAND (supports both Bash 5.1+ array and string).
if declare -p PROMPT_COMMAND 2>/dev/null | grep -q '^declare -a'; then
    __terminal_si_has_pre=0
    __terminal_si_has_post=0
    for __terminal_si_item in "${PROMPT_COMMAND[@]}"; do
        if [[ "$__terminal_si_item" == "__terminal_si_precmd" ]]; then
            __terminal_si_has_pre=1
        elif [[ "$__terminal_si_item" == "__terminal_si_prompt_command" ]]; then
            __terminal_si_has_post=1
        fi
    done
    if ((!__terminal_si_has_pre)); then
        PROMPT_COMMAND=("__terminal_si_precmd" "${PROMPT_COMMAND[@]}")
    fi
    if ((!__terminal_si_has_post)); then
        PROMPT_COMMAND+=("__terminal_si_prompt_command")
    fi
    unset __terminal_si_has_pre __terminal_si_has_post __terminal_si_item
else
    case ";${PROMPT_COMMAND:-};" in
        *";__terminal_si_precmd;"*) ;;
        *)
            if [[ -n "${PROMPT_COMMAND:-}" ]]; then
                PROMPT_COMMAND="__terminal_si_precmd;${PROMPT_COMMAND};__terminal_si_prompt_command"
            else
                PROMPT_COMMAND="__terminal_si_precmd;__terminal_si_prompt_command"
            fi
            ;;
    esac
fi

__terminal_si_capture_debug_trap
trap '__terminal_si_debug_trap' DEBUG
