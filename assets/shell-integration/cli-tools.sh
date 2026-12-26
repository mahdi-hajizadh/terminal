# Zero-config Modern CLI Toolkit integration for terminal (v0.7.0)
# Supports both Bash and Zsh.
# Activates only when TERMINAL_CLI_TOOLKIT=1 (controlled by cli_toolkit in config.ini).

# Guard against non-interactive shells, opt-out, and double-sourcing.
case "$-" in
    *i*) ;;
    *) return 0 ;;
esac

if [ "${TERMINAL_CLI_TOOLKIT:-0}" != "1" ]; then
    return 0
fi

if [ -n "${__TERMINAL_CLI_TOOLS_LOADED:-}" ]; then
    return 0
fi
__TERMINAL_CLI_TOOLS_LOADED=1

# Ensure $HOME/.local/bin is in PATH if it exists and is not already present.
if [ -n "${HOME:-}" ] && [ -d "${HOME}/.local/bin" ]; then
    case ":${PATH:-}:" in
        *":${HOME}/.local/bin:"*) ;;
        *) export PATH="${HOME}/.local/bin${PATH:+:${PATH}}" ;;
    esac
fi

# Yazi file manager wrapper: changes shell cwd to the last visited directory on exit.
if command -v yazi >/dev/null 2>&1; then
    y() {
        local tmp cwd
        tmp="$(mktemp -t "yazi-cwd.XXXXXX")" || return 1
        command yazi "$@" --cwd-file="$tmp"
        IFS= read -r -d '' cwd < "$tmp" || true
        if [ -n "${cwd:-}" ] && [ "$cwd" != "$PWD" ] && [ -d "$cwd" ]; then
            builtin cd -- "$cwd"
        fi
        rm -f -- "$tmp"
    }
fi

# eza modern ls replacement.
if command -v eza >/dev/null 2>&1; then
    alias ls='eza --icons=auto --group-directories-first --hyperlink'
    alias ll='eza -la --icons=auto --git --group-directories-first --hyperlink'
    alias la='eza -a --icons=auto --group-directories-first'
    alias lt='eza --tree --level=2 --icons=auto --hyperlink'
fi

# bat syntax-highlighted pager (with Debian/Ubuntu batcat fallback).
__terminal_bat_cmd=""
if command -v bat >/dev/null 2>&1; then
    __terminal_bat_cmd="bat"
elif command -v batcat >/dev/null 2>&1; then
    __terminal_bat_cmd="batcat"
    alias bat='batcat'
fi

if [ -n "$__terminal_bat_cmd" ]; then
    alias catp="${__terminal_bat_cmd} --paging=never --style=plain"
    if [ -z "${MANPAGER+x}" ]; then
        export MANPAGER="sh -c 'col -bx | ${__terminal_bat_cmd} -l man -p'"
        export MANROFFOPT="-c"
    fi
fi

# fzf fuzzy finder with clean dark palette, previews, and shell keybindings.
if command -v fzf >/dev/null 2>&1; then
    if [ -z "${FZF_DEFAULT_OPTS+x}" ]; then
        export FZF_DEFAULT_OPTS="--height 40% --layout=reverse --border=rounded --color=bg+:#2e3440,bg:-1,spinner:#88c0d0,hl:#61afef,fg:#d8dee9,header:#61afef,info:#e5c07b,pointer:#88c0d0,marker:#98c379,fg+:#eceff4,prompt:#61afef,hl+:#7ec1f6,border:#4c566a"
    fi
    if [ -z "${FZF_CTRL_T_OPTS+x}" ] && [ -n "$__terminal_bat_cmd" ]; then
        export FZF_CTRL_T_OPTS="--preview '${__terminal_bat_cmd} --color=always --style=numbers --line-range=:200 {} 2>/dev/null || ls -la {}'"
    fi
    if [ -z "${FZF_ALT_C_OPTS+x}" ] && command -v eza >/dev/null 2>&1; then
        export FZF_ALT_C_OPTS="--preview 'eza --tree --level=2 --color=always --icons=always {}'"
    fi

    if [ -n "${BASH_VERSION:-}" ]; then
        if fzf --bash >/dev/null 2>&1; then
            eval "$(fzf --bash)"
        elif [ -r /usr/share/doc/fzf/examples/key-bindings.bash ]; then
            . /usr/share/doc/fzf/examples/key-bindings.bash
        fi
    elif [ -n "${ZSH_VERSION:-}" ]; then
        if fzf --zsh >/dev/null 2>&1; then
            eval "$(fzf --zsh)"
        elif [ -r /usr/share/doc/fzf/examples/key-bindings.zsh ]; then
            . /usr/share/doc/fzf/examples/key-bindings.zsh
        fi
    fi
fi
unset __terminal_bat_cmd

# zoxide smarter cd (must initialize before starship so starship preserves its prompt hook).
if command -v zoxide >/dev/null 2>&1; then
    if [ -n "${BASH_VERSION:-}" ]; then
        eval "$(zoxide init bash)"
    elif [ -n "${ZSH_VERSION:-}" ]; then
        eval "$(zoxide init zsh)"
    fi
fi

# starship prompt (shell integration wraps PROMPT_COMMAND/PROMPT after this runs).
if command -v starship >/dev/null 2>&1; then
    if [ -n "${BASH_VERSION:-}" ]; then
        eval "$(starship init bash)"
    elif [ -n "${ZSH_VERSION:-}" ]; then
        eval "$(starship init zsh)"
    fi
fi
