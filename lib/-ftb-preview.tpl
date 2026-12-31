# Stop the fzf child on an invalid selection. Returning from this sourced
# file would still run the user's preview or binding without its context.
[[ -r ${1-} ]] || exit 0
local -a _ftb_line=("${(@0)"$(<"$1")"}")
(( $#_ftb_line == 4 )) || exit 0
[[ $_ftb_line[4] == *[1-9]* && $_ftb_line[4] != *[^0-9]* ]] || exit 0
export desc="$_ftb_line[2]"

zmodload zsh/mapfile
local _ftb_compcap_file=__FTB_COMPCAP__
local _ftb_groups_file=__FTB_GROUPS__
local -a _ftb_compcap=("${(@f)mapfile[$_ftb_compcap_file]-}")
local -a _ftb_groups=("${(@f)mapfile[$_ftb_groups_file]-}")
local bs=$'\2'

local _ftb_match="${_ftb_compcap[10#$_ftb_line[4]]-}"
[[ $_ftb_match == "$desc$bs"* ]] || exit 0
local -a _ftb_fields=("${(@0)${_ftb_match#*$bs}}")
(( $#_ftb_fields % 2 == 0 )) || exit 0
local -A ctxt=("${_ftb_fields[@]}")
(( $+ctxt[word] )) || exit 0
# get group
if [[ ${ctxt[group]-} == [1-9]* && $ctxt[group] != *[^0-9]* ]]; then
  export group="${_ftb_groups[$ctxt[group]]-}"
fi
# get original word
export word="${(Q)ctxt[word]}"
# get real path if it is file
if (( $+ctxt[realdir] )); then
  export realpath="${ctxt[realdir]}$word"
fi
__FTB_WORDS_DUMP__

