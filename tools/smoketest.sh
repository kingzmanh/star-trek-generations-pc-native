#!/bin/sh
# Smoke test: every away mission and space combat started directly (tools/teststart.py),
# hidden and muted, briefing clicked through, a little movement; reports crashes, hangs,
# error lines, whether the 3D ran, and saves two screenshots per run in shots/smoke/.
# usage: tools/smoketest.sh [away|space|all]
cd "$(dirname "$0")/.."
PY=/c/Users/Msi/AppData/Local/Programs/Python/Python310/python.exe
export STG_ROOT="$(cygpath -w "$PWD/testroot")" STG_REGFILE=test_registry.txt STG_HIDDEN=1 STG_MUTE=1 STG_SHOTOUT=1
export STG_WINSIZE=1280x720 STG_WIDE=1 STG_RENDER=4 STG_DREDEBUG=1
mkdir -p shots/smoke
what=${1:-all}
run() {   # name, then the [Start] commands
    name=$1; shift
    $PY tools/teststart.py "$@" >/dev/null || { echo "$name: teststart failed"; return; }
    rm -f shots/shot_*.bmp
    STG_CLICK="410,197,7000;410,197,10000;410,227,13000;410,197,16000;410,227,19000" \
    STG_KEYS="25000:26:1500;27000:27:400;29000:26:800" STG_SHOT="24000;31000" STG_QUIT=33000 \
        timeout 70 ./Generations.exe >/dev/null 2>&1
    rc=$?
    log=generations.log
    dre=$(grep -c "dre: screen\|dre: picture" $log)
    fps=$(grep 'dre clock' $log | tail -1 | sed 's/.*: \([0-9]*\) frames in \([0-9]*\).*/\1 \2/' | awk '{if ($2) printf "%.0f", $1*1000/$2}')
    errs=$(grep -ciE "fatal|exception|access violation|unimplemented|error" $log)
    for t in 024000 031000; do
        [ -f shots/shot_$t.bmp ] && $PY -c "from PIL import Image; Image.open('shots/shot_$t.bmp').convert('RGB').resize((640,360)).save('shots/smoke/${name}_$t.png')"
    done
    lum=$($PY -c "
from PIL import Image, ImageStat
try: print('%.0f' % ImageStat.Stat(Image.open('shots/smoke/${name}_031000.png').convert('L')).mean[0])
except Exception: print('none')")
    echo "$name: exit $rc  3D $dre  fps ${fps:-none}  error-lines $errs  brightness $lum"
    [ $errs -gt 0 ] && grep -iE "fatal|exception|access violation|unimplemented|error" $log | sort | uniq -c | sort -rn | head -3 | sed 's/^/    /'
}
if [ "$what" != space ]; then
    for a in "1 Amargosa1Won Amargosa1Lost" "2 Arvada1Won Arvada1Lost" "3 Halee1Won Halee1Lost" "5 QurashWon QurashLost" \
             "6 AntiliosWon AntiliosLost" "7 BersusWon BersusLost" "9 GalorndonCore1Won GalorndonCore1Lost" \
             "10 EpsionWon EpsionLost" "12 VeridianWon VeridianLost" "13 EnterpriseWon EnterpriseLost" \
             "14 Amargosa2Won Amargosa2Lost" "15 GalorndonCore2Won GalorndonCore2Lost"; do
        set -- $a
        run "away$1" "ActionGame $a"
    done
fi
if [ "$what" != away ]; then
    for n in $(seq 1 25); do
        case $n in 1[3-9]|2[0-4]) lab=FightFleet$n ;; *) lab=SpaceCombat$n ;; esac
        run "space$n" "SpaceCombat $n ${lab}Won ${lab}Lost"
    done
fi
