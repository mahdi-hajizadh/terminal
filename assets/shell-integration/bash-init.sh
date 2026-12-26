# Zero-config Bash bootstrap for terminal (v0.5.0)
# Invoked automatically via: bash --rcfile <integration_dir>/bash-init.sh
# Sources system and user Bash rc files first, then loads terminal integration.

__terminal_si_self="${BASH_SOURCE[0]:-$0}"
case "$__terminal_si_self" in
    /*) __terminal_si_dir="${__terminal_si_self%/*}" ;;
    */*) __terminal_si_dir="${PWD}/${__terminal_si_self%/*}" ;;
    *) __terminal_si_dir="$PWD" ;;
esac
unset __terminal_si_self

if [[ -r /etc/bash.bashrc ]]; then
    source /etc/bash.bashrc
fi

if [[ -n "${HOME:-}" && -r "${HOME}/.bashrc" ]]; then
    source "${HOME}/.bashrc"
fi

if [[ -r "${__terminal_si_dir}/bash.sh" ]]; then
    source "${__terminal_si_dir}/bash.sh"
fi

unset __terminal_si_dir
