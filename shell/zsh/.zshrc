if (( ${+__vtepilot_real_zdir} )); then
    ZDOTDIR=$__vtepilot_real_zdir
else
    unset ZDOTDIR
fi
if [[ -r ${ZDOTDIR:-$HOME}/.zshrc ]]; then source "${ZDOTDIR:-$HOME}/.zshrc"; fi

function __vtepilot_take {
    emulate -L zsh
    [[ $CONTEXT == start && -z $PREBUFFER && -z $BUFFER ]] || return 0
    local suggestion
    suggestion=$(VTEPILOT_DESKTOP=$__vtepilot_desktop "$__vtepilot_bin" take "$__vtepilot_bridge") || return 0
    BUFFER=$suggestion
    CURSOR=${#BUFFER}
}
function __vtepilot_start {
    # Separate the two lines before the PTY can turn the embedded LF into CRLF.
    if [[ $__vtepilot_desktop == 1 && $1 == *$'\n'* ]]; then
        builtin printf '\033]777;vtepilot;%s;M%s\000%s\000%s\000' \
            "$__vtepilot_marker" "$PWD" "${1%%$'\n'*}" "${1#*$'\n'}" > /dev/tty
        return
    fi
    builtin printf '\033]777;vtepilot;%s;B%s\000%s\000' "$__vtepilot_marker" "$PWD" "$1" > /dev/tty
}
function __vtepilot_end {
    local rc=$? pipes="${(j: :)pipestatus}"
    unset __vtepilot_path_line __vtepilot_path_point __vtepilot_path_prefix
    builtin printf '\033]777;vtepilot;%s;E%s\000%s\000%s\000' "$__vtepilot_marker" "$rc" "$PWD" "$pipes" > /dev/tty
    return 0
}
preexec_functions=(__vtepilot_start "${preexec_functions[@]}")
precmd_functions=(__vtepilot_end "${precmd_functions[@]}")
zle -N __vtepilot_take
bindkey '^X^A' __vtepilot_take

if [[ $__vtepilot_desktop == 1 ]]; then
    function __vtepilot_path {
        emulate -L zsh
        [[ $CONTEXT == start && -z $PREBUFFER ]] || return 0
        local item
        item=$("$__vtepilot_bin" take-path "$__vtepilot_bridge") || return 0
        if [[ $BUFFER == "${__vtepilot_path_line-}" && $CURSOR == "${__vtepilot_path_point-}" ]]; then
            LBUFFER=$__vtepilot_path_prefix
        fi
        typeset -g __vtepilot_path_prefix=$LBUFFER
        LBUFFER+=$item
        typeset -g __vtepilot_path_line=$BUFFER __vtepilot_path_point=$CURSOR
    }
    zle -N __vtepilot_path
    bindkey '^X^P' __vtepilot_path

    function __vtepilot_run {
        emulate -L zsh
        [[ $CONTEXT == start && -z $PREBUFFER && -z $BUFFER ]] || return 0
        local suggestion
        suggestion=$("$__vtepilot_bin" take-run "$__vtepilot_bridge" "$PWD") || return 0
        [[ -n $suggestion ]] || return 0
        BUFFER=$suggestion
        CURSOR=${#BUFFER}
        zle .accept-line
    }
    zle -N __vtepilot_run
    bindkey '^X^]' __vtepilot_run
fi

# Zsh draws a padded "partial line" marker before precmd. End capture
# before that redraw, including when the last output has no newline.
PROMPT_EOL_MARK=$'%{\033]777;vtepilot;'"$__vtepilot_marker"$';P\007%}'"${PROMPT_EOL_MARK-'%B%S%#%s%b'}"
