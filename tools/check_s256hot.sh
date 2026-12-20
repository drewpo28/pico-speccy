#!/bin/bash
# tools/check_s256hot.sh <build dir>: the .s256hot sections (Spec256Int.h) run from a heap copy,
# so a relative branch to any other section would land in nowhere, and an absolute address of the
# section itself (a jump table of .word entries) leads back into the flash copy: right but slow,
# and the frame loop then stays there. Prints what it finds; 0 = clean.
bad=0; seen=0
while read -r o; do
    seen=$((seen + 1))
    out=$(arm-none-eabi-objdump -dr -j .s256hot "$o" | grep -E 'R_ARM_(THM_(CALL|JUMP|PC)|REL32|GOT|CALL|JUMP)')
    loc=$(arm-none-eabi-objdump -t "$o" | awk '$0 ~ / \.s256hot[ \t]/ { print $NF }')
    while read -r l; do
        [ -z "$l" ] && continue
        t=${l##* }; t=${t##*$'\t'}; t=${t%%[+-]0x*}
        grep -qxF -- "$t" <<< "$loc" || { echo "$(basename "$o"): $l"; bad=$((bad + 1)); }
    done <<< "$out"
    while read -r l; do
        [ -z "$l" ] && continue
        t=${l##* }; t=${t##*$'\t'}; t=${t%%[+-]0x*}
        grep -qxF -- "$t" <<< "$loc"$'\n.s256hot' && { echo "$(basename "$o"): $l"; bad=$((bad + 1)); }
    done < <(arm-none-eabi-objdump -r -j .s256hot "$o" | grep R_ARM_ABS32)
done < <(find "$1" -name 'Spec256*.cpp.o*')
[ $seen -ge 2 ] || { echo "only $seen object(s) found in $1"; exit 2; }
echo "$seen objects, $bad ways out of the .s256hot copy"; [ $bad = 0 ]
