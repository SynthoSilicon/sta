# Writes tcl_lists.txt: Tcl-list inputs and the canonical form real Tcl gives
# them ([list {*}$input]), for the Tcl-list codec's tests (STA-003).
# Regenerate with: tclsh gen_tcl_lists.tcl > tcl_lists.txt
#
# Each line is <input> TAB <canonical> TAB <element count>, where backslash,
# newline and tab are written \\, \n and \t.

proc escape {s} { string map [list "\\" "\\\\" "\n" "\\n" "\t" "\\t"] $s }

set inputs {}
# Canonical forms of interesting element lists.
foreach elements [list \
    [list] [list a] [list a b c] [list ""] [list "" ""] [list "a b"] \
    [list "a{b"] [list "a}"] [list "{a}"] [list "{a} b"] [list "{a b}c"] \
    [list "a\\"] [list "a b\\"] [list "#x" "#y"] [list "x" "#y"] [list "a\$b"] \
    [list "\[x\]"] [list ";"] [list "\"q\""] [list "a\"b"] [list "a\nb"] \
    [list "a\tb"] [list "\\{a"] [list "\\"] [list "{"] [list "}"] [list "\}\{"] \
    [list "a\\ b"] [list "\\u_core/r\[0\] " "\\bus\[3\] "] \
    [list "u1/u2/A" "net:u1/n3" "pin:u1/u2/A"] [list "a {b {c d}} e"] \
    [list [list a [list b [list c d]]] e] [list "{}"] [list "{ }"] [list " a"] \
    [list "a "] [list "x\\\ny"] [list "é" "Ω"] [list "a\\nb"] [list "\{\}\{"] \
    [list "\{a\\\}"] [list "a\\\{"] ] {
    lappend inputs [list {*}$elements]
}
# Hand-written, non-canonical inputs.
lappend inputs "  a   b  " "\ta\nb\n" "\"a b\" c" "a\\ b" "{a b} \"c\\nd\"" \
    "a\\x41z" "\\u00e9" "\"\\{\"" "a\\\nb" "{a\\\nb}" "\"a\\\nb\"" "{a\\}b}" \
    "{a\\{b}" "\"\"" "{}" "\\\\" "\\{" "a\\101b" "{{a b} {c {d e}}}" \
    "\\\\u_core/r\\\[0\\\]\\ " "{\\u_core/r\[0\] }" "\"a\" \"b\"" "a\\tb"

foreach input $inputs {
    set canonical [list {*}$input]
    puts "[escape $input]\t[escape $canonical]\t[llength $input]"
}
