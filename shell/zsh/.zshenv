typeset __vtepilot_zdir=$ZDOTDIR
if [[ -n ${VTEPILOT_OLD_ZDOTDIR+x} ]]; then
    export ZDOTDIR=$VTEPILOT_OLD_ZDOTDIR
    unset VTEPILOT_OLD_ZDOTDIR
else
    unset ZDOTDIR
fi
typeset __vtepilot_marker=$VTEPILOT_MARKER __vtepilot_bridge=$VTEPILOT_SOCKET __vtepilot_bin=$VTEPILOT_BIN
typeset __vtepilot_desktop=${VTEPILOT_DESKTOP-}
unset VTEPILOT_MARKER VTEPILOT_SOCKET VTEPILOT_BIN VTEPILOT_DESKTOP
if [[ -r ${ZDOTDIR:-$HOME}/.zshenv ]]; then source "${ZDOTDIR:-$HOME}/.zshenv"; fi
if (( ${+ZDOTDIR} )); then typeset __vtepilot_real_zdir=$ZDOTDIR; fi
ZDOTDIR=$__vtepilot_zdir
