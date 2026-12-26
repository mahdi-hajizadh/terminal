# Zero-config Modern CLI Toolkit integration for terminal (v0.7.0) - Fish shell
# Activates only when TERMINAL_CLI_TOOLKIT=1 (controlled by cli_toolkit in config.ini).

if not status is-interactive
    return
end

if test "$TERMINAL_CLI_TOOLKIT" != "1"
    return
end

if set -q __terminal_cli_tools_loaded
    return
end
set -g __terminal_cli_tools_loaded 1

# Ensure $HOME/.local/bin is in PATH if it exists and is not already present.
if test -n "$HOME"; and test -d "$HOME/.local/bin"
    if not contains -- "$HOME/.local/bin" $PATH
        if functions -q fish_add_path
            fish_add_path "$HOME/.local/bin"
        else
            set -gx PATH "$HOME/.local/bin" $PATH
        end
    end
end

# Yazi file manager wrapper: changes shell cwd to the last visited directory on exit.
if command -v yazi >/dev/null 2>&1
    function y
        set -l tmp (mktemp -t "yazi-cwd.XXXXXX")
        if test -z "$tmp"
            return 1
        end
        command yazi $argv --cwd-file="$tmp"
        if read -z cwd < "$tmp"; and test -n "$cwd"; and test "$cwd" != "$PWD"; and test -d "$cwd"
            builtin cd -- "$cwd"
        end
        rm -f -- "$tmp"
    end
end

# eza modern ls replacement.
if command -v eza >/dev/null 2>&1
    alias ls 'eza --icons=auto --group-directories-first --hyperlink'
    alias ll 'eza -la --icons=auto --git --group-directories-first --hyperlink'
    alias la 'eza -a --icons=auto --group-directories-first'
    alias lt 'eza --tree --level=2 --icons=auto --hyperlink'
end

# bat syntax-highlighted pager (with Debian/Ubuntu batcat fallback).
set -l __terminal_bat_cmd ""
if command -v bat >/dev/null 2>&1
    set __terminal_bat_cmd bat
else if command -v batcat >/dev/null 2>&1
    set __terminal_bat_cmd batcat
    alias bat batcat
end

if test -n "$__terminal_bat_cmd"
    alias catp "$__terminal_bat_cmd --paging=never --style=plain"
    if not set -q MANPAGER
        set -gx MANPAGER "sh -c 'col -bx | $__terminal_bat_cmd -l man -p'"
        set -gx MANROFFOPT "-c"
    end
end

# fzf fuzzy finder with clean dark palette, previews, and Fish keybindings.
if command -v fzf >/dev/null 2>&1
    if not set -q FZF_DEFAULT_OPTS
        set -gx FZF_DEFAULT_OPTS "--height 40% --layout=reverse --border=rounded --color=bg+:#2e3440,bg:-1,spinner:#88c0d0,hl:#61afef,fg:#d8dee9,header:#61afef,info:#e5c07b,pointer:#88c0d0,marker:#98c379,fg+:#eceff4,prompt:#61afef,hl+:#7ec1f6,border:#4c566a"
    end
    if not set -q FZF_CTRL_T_OPTS; and test -n "$__terminal_bat_cmd"
        set -gx FZF_CTRL_T_OPTS "--preview '$__terminal_bat_cmd --color=always --style=numbers --line-range=:200 {} 2>/dev/null || ls -la {}'"
    end
    if not set -q FZF_ALT_C_OPTS; and command -v eza >/dev/null 2>&1
        set -gx FZF_ALT_C_OPTS "--preview 'eza --tree --level=2 --color=always --icons=always {}'"
    end

    if fzf --fish >/dev/null 2>&1
        fzf --fish | source
    else if test -r /usr/share/doc/fzf/examples/key-bindings.fish
        source /usr/share/doc/fzf/examples/key-bindings.fish
    end
end

# zoxide smarter cd.
if command -v zoxide >/dev/null 2>&1
    zoxide init fish | source
end

# starship prompt (shell integration wraps fish_prompt after this runs).
if command -v starship >/dev/null 2>&1
    starship init fish | source
end
