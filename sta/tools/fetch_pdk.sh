#!/usr/bin/env bash
# Fetches an open PDK's standard cells (Liberty and SPICE netlists) and ngspice
# device models, for the tests and studies that need real ones (plan §7.3a).
#
#   STA_PDK_DIR=<directory> tools/fetch_pdk.sh sky130|gf180mcu|ihp-sg13g2 ...
#
# Each goes into $STA_PDK_DIR/<pdk>/, with SOURCE saying what it is; one that is
# there already, from the same source, is left as it is. All are Apache-2.0
# (IHP's Verilog-A models have terms of their own), and none of it is committed.
# Needs curl, tar and zstd, or git for ihp-sg13g2.
set -euo pipefail

usage() { sed -n '2,/^set /p' "$0" | sed '$d; s/^# \{0,1\}//' >&2; exit 2; }
die() { echo "fetch_pdk: $*" >&2; exit 1; }
need() { local p; for p; do command -v "$p" > /dev/null || die "$p isn't installed"; done; }

[ $# -gt 0 ] || usage
for pdk; do
    case $pdk in sky130 | gf180mcu | ihp-sg13g2) ;; *) usage ;; esac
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
sky130() {
    need curl tar zstd sha256sum
    archive $sky130_source common.tar.zst 5c7b29ca868346b3c6669db5251000f583f51372af66d56d895bf99e2fe7bc9f \
        'sky130A/.config/*' 'sky130A/libs.tech/ngspice/*'
    archive $sky130_source sky130_fd_pr.tar.zst 66a83db0a46d0d2d20d823d11e5167ea0b811c2ee4374e0e5f1efb49e7e85fac \
        'sky130A/libs.ref/sky130_fd_pr/spice/*'
    archive $sky130_source sky130_fd_sc_hd.tar.zst 47ad968db10c1bd776ce1bff72f2f3103668b0a606e62f6f1d531d58d9646c79 \
        'sky130A/libs.ref/sky130_fd_sc_hd/lib/*' 'sky130A/libs.ref/sky130_fd_sc_hd/spice/*' 'sky130A/libs.ref/sky130_fd_sc_hd/cdl/*'
}

gf180mcu_source=gf180mcu-354ca965b3ea7bc881dc849e27f00d1e1d7a2376
gf180mcu() {
    need curl tar zstd sha256sum
    archive $gf180mcu_source common.tar.zst 814a0760d314fca5306e4bfc697a8193e2ffbbc0d0db4a516188933b005f17b7 \
        'gf180mcuD/.config/*' 'gf180mcuD/libs.tech/ngspice/*'
    archive $gf180mcu_source gf180mcu_fd_sc_mcu7t5v0.tar.zst 91c928b9b9775494aaaeca652bc9b31b400665a834f24d9e29cdd3e7cb04dd49 \
        'gf180mcuD/libs.ref/gf180mcu_fd_sc_mcu7t5v0/lib/*' 'gf180mcuD/libs.ref/gf180mcu_fd_sc_mcu7t5v0/spice/*' \
        'gf180mcuD/libs.ref/gf180mcu_fd_sc_mcu7t5v0/cdl/*'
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
        gf180mcu) fetch gf180mcu "$gf180mcu_source" gf180mcu ;;
        ihp-sg13g2) fetch ihp-sg13g2 "$ihp_source" ihp ;;
    esac
done
