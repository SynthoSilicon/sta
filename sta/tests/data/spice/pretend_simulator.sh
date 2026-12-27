#!/bin/sh
# A pretend simulator: every value it measures is STA's own, from manifest.tcl, times
# FACTOR (1.25), and a register captures from its setup or hold time times FACTOR on.
# $1 is the deck and $2 the log. Values whose name matches $SKIP fail.
# The search for a margin has a numbered copy of the deck for each try, and a glitch has a second deck.
name=$(basename "$1" | sed "s/_constraint_[0-9]*\.sp$/_constraint.sp/; s/_half\.sp$/.sp/")
if [ "$name" = "$FAIL" ]; then
    echo "pretend simulator: no" >&2
    exit 1
fi
awk -v deck="$name" -v factor="${FACTOR:-1.25}" -v skip="${SKIP:-^$}" '
    function option(line, key) { sub(".*[ {]" key " ", "", line); sub(/[ }].*/, "", line); return line }
    BEGIN { print "Measurements for Transient Analysis" }
    FNR == NR {
        if (index($0, "sta_spice_deck -deck " deck " ") != 1) next
        listed = $0
        next
    }
    /^\.param sta_margin=/ { split($0, p, "="); margin = p[2] + 0; searching = 1 }
    END {
        if (searching) {
            high = option(listed, "high"); low = option(listed, "low")
            wanted = option(listed, "ends_high") + 0 ? high : low
            end = margin >= option(listed, "value") * factor ? wanted : high + low - wanted
            print "t_pair = " margin; print "v_end = " end; print "v_least = " wanted; print "v_most = " wanted
            print "d_out = 1e-10"
            exit
        }
        sub(/.*-measures \{\{/, "", listed); sub(/\}\}.*/, "", listed)
        n = split(listed, measures, /\} \{/)
        for (i = 1; i <= n; ++i) {
            split(measures[i], w, " ")
            if (w[1] !~ skip) print w[1] " = " w[7] * factor
        }
    }' "$(dirname "$1")/manifest.tcl" "$1" > "$2"
