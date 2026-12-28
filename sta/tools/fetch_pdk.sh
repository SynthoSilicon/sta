#!/usr/bin/env bash
# Fetches an open PDK's standard cells (Liberty and SPICE netlists) and ngspice
# device models, for the tests and studies that need real ones (plan §7.3a).
#
#   STA_PDK_DIR=<directory> tools/fetch_pdk.sh sky130|sky130-extracted|gf180mcu|gf180mcu-extracted|ihp-sg13g2 ...
#
# Each goes into $STA_PDK_DIR/<pdk>/, with SOURCE saying what it is; one that is
# there already, from the same source, is left as it is. All are Apache-2.0
# (IHP's Verilog-A models have terms of their own), and none of it is committed.
# Needs curl, tar and zstd, or git for ihp-sg13g2.
#
# sky130-extracted (after sky130) is made here, for simulations to compare a library
# with: SKY130's own cell netlists have no wire or junction capacitance, which makes
# them too fast by a quarter. Magic, built for it, extracts cells.spice from the cells'
# layouts, and models.spice has only the device models that they need, by corner (tt, ff,
# ss, sf, fs): ngspice reads it in a fraction of a second instead of ten. It needs what
# sky130 needs, git, a C compiler, m4 and the headers of Tcl, Tk and X11.
#
# gf180mcu-extracted (after gf180mcu) has GF180MCU's cells likewise, for the models in gf180mcu.
set -euo pipefail

usage() { sed -n '2,/^set /p' "$0" | sed '$d; s/^# \{0,1\}//' >&2; exit 2; }
die() { echo "fetch_pdk: $*" >&2; exit 1; }
need() { local p; for p; do command -v "$p" > /dev/null || die "$p isn't installed"; done; }

[ $# -gt 0 ] || usage
for pdk; do
    case $pdk in sky130 | sky130-extracted | gf180mcu | gf180mcu-extracted | ihp-sg13g2) ;; *) usage ;; esac
done
[ -n "${STA_PDK_DIR:-}" ] || die "set STA_PDK_DIR to the directory for the PDKs"
mkdir -p "$STA_PDK_DIR"
cd "$STA_PDK_DIR"

work=
trap '[ -z "$work" ] || rm -rf "$work"' EXIT

# The SKY130 and GF180MCU sources have a file or two for each cell: complete
# libraries come from an open_pdks build, which these releases are. Each file is
# checked against its SHA-256.
releases=https://github.com/fossi-foundation/ciel-releases/releases/download

# archive <release> <file> <sha256> <path in it>...: unpacks those paths here.
archive() {
    local release=$1 file=$2 sum=$3
    shift 3
    echo "fetch_pdk: $release/$file"
    curl -fL --retry 3 --silent --show-error -o "$file" "$releases/$release/$file"
    echo "$sum  $file" | sha256sum --check --quiet || die "$file isn't the file it should be"
    zstd -dcq "$file" | tar -xf - --wildcards "$@"
    rm "$file"
}

sky130_source=sky130-f6eeac7dad085ffcc829ccfd721f7b4ce39edcf7
sky130_common=5c7b29ca868346b3c6669db5251000f583f51372af66d56d895bf99e2fe7bc9f
sky130_cells=47ad968db10c1bd776ce1bff72f2f3103668b0a606e62f6f1d531d58d9646c79
sky130() {
    need curl tar zstd sha256sum
    archive $sky130_source common.tar.zst $sky130_common \
        'sky130A/.config/*' 'sky130A/libs.tech/ngspice/*'
    archive $sky130_source sky130_fd_pr.tar.zst 66a83db0a46d0d2d20d823d11e5167ea0b811c2ee4374e0e5f1efb49e7e85fac \
        'sky130A/libs.ref/sky130_fd_pr/spice/*'
    archive $sky130_source sky130_fd_sc_hd.tar.zst $sky130_cells \
        'sky130A/libs.ref/sky130_fd_sc_hd/lib/*' 'sky130A/libs.ref/sky130_fd_sc_hd/spice/*' 'sky130A/libs.ref/sky130_fd_sc_hd/cdl/*'
}

magic_commit=d77f505d1c34b54948a9eb507b32aa5bb7d5914a # 8.3.720
sky130_extracted_source="$sky130_source, extracted with magic $magic_commit (1)"
# extract_cells <PDK's directory> <cell library> <least number of cells>: builds Magic and
# makes cells.spice of the library's layouts, which are here with Magic's setup.
extract_cells() {
    local here=$PWD pdk=$1 library=$2 least=$3
    echo "fetch_pdk: building magic $magic_commit"
    git init -q magic
    # Joined with &&: set -e doesn't count in a command that || follows.
    (
        cd magic &&
            git remote add origin https://github.com/RTimothyEdwards/magic.git &&
            git fetch -q --depth 1 origin "$magic_commit" &&
            git checkout -q FETCH_HEAD &&
            ./configure --prefix="$here/tool" --without-opengl --without-cairo CFLAGS=-O2 &&
            make database/database.h &&
            make -j2 &&
            make install
    ) > magic.log 2>&1 || { tail -n 30 magic.log >&2; die "magic doesn't build"; }
    mkdir cells
    cat > extract.tcl <<EOT
drc off
crashbackups stop
extract path .
ext2spice format ngspice
ext2spice scale off
ext2spice cthresh 0
ext2spice rthresh 0
ext2spice subcircuit top on
foreach file [lsort [glob $here/$pdk/libs.ref/$library/mag/${library}__*.mag]] {
    set cell [file rootname [file tail \$file]]
    load \$cell -quiet
    select top cell
    extract all
    ext2spice -o \$cell.spice \$cell
}
quit -noprompt
EOT
    (cd cells && PDK_ROOT=$here ../tool/bin/magic -dnull -noconsole -rcfile "../$pdk/libs.tech/magic/$pdk.magicrc" ../extract.tcl) < /dev/null > extract.log 2>&1 ||
        { tail -n 30 extract.log >&2; die "magic can't extract the cells"; }
    # Magic ends with 0 even when it couldn't do any of it.
    cat cells/*.spice > cells.spice || { tail -n 30 extract.log >&2; die "magic made no netlists"; }
    [ "$(grep -c '^\.subckt' cells.spice)" -ge "$least" ] || die "magic extracted too few cells"
    rm -rf "$pdk" magic tool cells magic.log extract.tcl extract.log
}

sky130_extracted() {
    need git cc make m4 zstd
    local device corner file
    [ -d ../sky130/sky130A ] || die "sky130-extracted needs sky130: fetch that first"
    archive $sky130_source common.tar.zst $sky130_common 'sky130A/libs.tech/magic/*'
    archive $sky130_source sky130_fd_sc_hd.tar.zst $sky130_cells 'sky130A/libs.ref/sky130_fd_sc_hd/mag/*'
    extract_cells sky130A sky130_fd_sc_hd 401
    for corner in tt ff ss sf fs; do
        echo ".lib $corner"
        echo ".param mc_mm_switch=0 mc_pr_switch=0"
        for device in nfet_01v8 pfet_01v8_hvt; do
            for file in $corner.pm3 mismatch.corner; do
                echo ".include \"../sky130/sky130A/libs.ref/sky130_fd_pr/spice/sky130_fd_pr__${device}__$file.spice\""
            done
        done
        echo ".include \"../sky130/sky130A/libs.tech/ngspice/corners/$corner/nonfet.spice\""
        echo ".include \"../sky130/sky130A/libs.tech/ngspice/all.spice\""
        echo ".endl $corner"
    done > models.spice
}

gf180mcu_source=gf180mcu-354ca965b3ea7bc881dc849e27f00d1e1d7a2376
gf180mcu_common=814a0760d314fca5306e4bfc697a8193e2ffbbc0d0db4a516188933b005f17b7
gf180mcu_cells=91c928b9b9775494aaaeca652bc9b31b400665a834f24d9e29cdd3e7cb04dd49
gf180mcu() {
    need curl tar zstd sha256sum
    archive $gf180mcu_source common.tar.zst $gf180mcu_common \
        'gf180mcuD/.config/*' 'gf180mcuD/libs.tech/ngspice/*'
    archive $gf180mcu_source gf180mcu_fd_sc_mcu7t5v0.tar.zst $gf180mcu_cells \
        'gf180mcuD/libs.ref/gf180mcu_fd_sc_mcu7t5v0/lib/*' 'gf180mcuD/libs.ref/gf180mcu_fd_sc_mcu7t5v0/spice/*' \
        'gf180mcuD/libs.ref/gf180mcu_fd_sc_mcu7t5v0/cdl/*'
}

gf180mcu_extracted_source="$gf180mcu_source, extracted with magic $magic_commit (1)"
gf180mcu_extracted() {
    need git cc make m4 zstd
    [ -d ../gf180mcu/gf180mcuD ] || die "gf180mcu-extracted needs gf180mcu: fetch that first"
    archive $gf180mcu_source common.tar.zst $gf180mcu_common 'gf180mcuD/libs.tech/magic/*'
    archive $gf180mcu_source gf180mcu_fd_sc_mcu7t5v0.tar.zst $gf180mcu_cells \
        'gf180mcuD/libs.ref/gf180mcu_fd_sc_mcu7t5v0/mag/*'
    extract_cells gf180mcuD gf180mcu_fd_sc_mcu7t5v0 229
}

ihp_commit=e73adb4045731ddec21634146d536380057f6a26
ihp_source=IHP-GmbH/IHP-Open-PDK@$ihp_commit
# Its MOS models are in Verilog-A, which ngspice needs compiled (openvaf-compile-va.sh
# there does it).
ihp() {
    need git
    echo "fetch_pdk: $ihp_source"
    git init -q .
    git remote add origin https://github.com/IHP-GmbH/IHP-Open-PDK.git
    git sparse-checkout set --no-cone /LICENSE \
        /ihp-sg13g2/libs.ref/sg13g2_stdcell/lib/ /ihp-sg13g2/libs.ref/sg13g2_stdcell/spice/ \
        /ihp-sg13g2/libs.ref/sg13g2_stdcell/cdl/ /ihp-sg13g2/libs.tech/ngspice/ '!/ihp-sg13g2/libs.tech/ngspice/install.py' \
        /ihp-sg13g2/libs.tech/verilog-a/
    git fetch -q --depth 1 --filter=blob:none origin "$ihp_commit"
    git checkout -q FETCH_HEAD
    rm -rf .git
}

# fetch <pdk> <source> <function>: into a directory of its own first, so a PDK
# that is there is whole.
fetch() {
    local pdk=$1 source=$2
    if [ "$(cat "$pdk/SOURCE" 2> /dev/null)" = "$source" ]; then
        echo "fetch_pdk: $STA_PDK_DIR/$pdk is there already"
        return
    fi
    [ ! -e "$pdk" ] || die "$STA_PDK_DIR/$pdk is there from another source; delete it first"
    work=$(mktemp -d "$PWD/.$pdk.XXXXXX")
    chmod 755 "$work"
    cd "$work"
    $3
    echo "$source" > SOURCE
    cd ..
    mv "$work" "$pdk"
    work=
    echo "fetch_pdk: $STA_PDK_DIR/$pdk"
}

for pdk; do
    case $pdk in
        sky130) fetch sky130 "$sky130_source" sky130 ;;
        sky130-extracted) fetch sky130-extracted "$sky130_extracted_source" sky130_extracted ;;
        gf180mcu) fetch gf180mcu "$gf180mcu_source" gf180mcu ;;
        gf180mcu-extracted) fetch gf180mcu-extracted "$gf180mcu_extracted_source" gf180mcu_extracted ;;
        ihp-sg13g2) fetch ihp-sg13g2 "$ihp_source" ihp ;;
    esac
done
