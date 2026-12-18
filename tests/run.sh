#!/bin/sh
# host unit tests for platform-neutral runtime code (Linux/macOS, any C++20 compiler)
set -e
cd "$(dirname "$0")/.."
c++ -std=c++20 -O1 -Isdk/runtime tests/frame_stats_test.cpp sdk/runtime/core/frame_stats.cpp -o /tmp/frame_stats_test -lpthread
/tmp/frame_stats_test
# Online Play's games list hooks (no game data)
c++ -std=c++20 -O1 -Isrc tests/online_games_test.cpp src/common/online_games.cpp src/common/datagram_check.cpp -o /tmp/online_games_test
/tmp/online_games_test
# downloadable content import: made-up packs (make_dlc.py), no game files needed
T=$(mktemp -d)
C="$T/src/E/TDATA/4D530017/\$C"
python3 tests/make_dlc.py "$C" >/dev/null
python3 tests/make_dlc.py "$C" --offer 0xF1 --damage >/dev/null
python3 tests/make_dlc.py "$C" --offer 0xF4 --region 4 >/dev/null
python3 tests/make_dlc.py "$T/src/content" --update >/dev/null
python3 tests/make_dlc.py "$T/src/E/TDATA/4D530004/\$C" --title 4D530004 >/dev/null
mkdir -p "$T/src/E/TDATA/4D530017/\$U/0001"
c++ -std=c++20 -O1 -Isdk/runtime tests/dlc_import_test.cpp sdk/runtime/core/dlc_import.cpp sdk/runtime/kernel/crypto.cpp -o "$T/dlc_import_test"
"$T/dlc_import_test" "$T/src" "$T/hdd"
rm -rf "$T"
# the return address check in the recompiled code (cpu/x86_ops.h)
c++ -std=c++20 -O1 -Isdk/runtime tests/ret_check_test.cpp -o /tmp/ret_check_test
/tmp/ret_check_test
# the games list's datagrams in the game's own shape (src/common/datagram_check.cpp): made-up ones, no game data
c++ -std=c++20 -O1 -Isrc tests/datagram_check_test.cpp src/common/datagram_check.cpp -o /tmp/datagram_check_test
/tmp/datagram_check_test
# System Link's own XNADDR made each adapter's (sdk/runtime/xdk/xnaddr_swap.h)
c++ -std=c++20 -O1 -Isdk/runtime tests/xnaddr_swap_test.cpp -o /tmp/xnaddr_swap_test
/tmp/xnaddr_swap_test
# Online Play's per-socket datagram queue (sdk/runtime/xdk/datagram_queue.h): order, bounds, threads
c++ -std=c++20 -O1 -Isdk/runtime tests/datagram_queue_test.cpp -o /tmp/datagram_queue_test -lpthread
/tmp/datagram_queue_test
# LAN / Virtual LAN's per-sender limit (sdk/runtime/xdk/sender_cap.h) and addresses as tags in the log (net_redact.h)
c++ -std=c++20 -O1 -Isdk/runtime tests/sender_cap_test.cpp -o /tmp/sender_cap_test
/tmp/sender_cap_test
c++ -std=c++20 -O1 -Isdk/runtime tests/net_redact_test.cpp -o /tmp/net_redact_test
/tmp/net_redact_test
# the games list's ping per game (sdk/runtime/xdk/lan_ping.h)
c++ -std=c++20 -O1 -Isdk/runtime tests/lan_ping_test.cpp -o /tmp/lan_ping_test
/tmp/lan_ping_test
# game import: needs a folder with the game's default.xbe (GAME_DIR, default /home/claude/game); builds small
# images from a subset with make_xiso.py
GAME_DIR=${GAME_DIR:-/home/claude/game}
if [ -f "$GAME_DIR/default.xbe" ]; then
    T=$(mktemp -d)
    mkdir -p "$T/sub/stream" "$T/sub/romdata/common" "$T/sub/romdata/area" "$T/work"
    cp "$GAME_DIR/default.xbe" "$T/sub/"
    cp "$GAME_DIR"/stream/*.sth "$T/sub/stream/"
    cp "$GAME_DIR/romdata/common/usa.pak" "$GAME_DIR/romdata/common/nus_config_x.txt" "$T/sub/romdata/common/"
    cp -r "$GAME_DIR/romdata/area/opening" "$T/sub/romdata/area/"
    python3 tests/make_xiso.py "$T/sub" "$T/work/sub.iso"
    python3 tests/make_xiso.py --full "$T/sub" "$T/sub_full.iso"
    c++ -std=c++20 -O1 -Isdk/runtime tests/game_import_test.cpp sdk/runtime/core/game_import.cpp \
        sdk/runtime/kernel/disc.cpp sdk/runtime/kernel/crypto.cpp -o "$T/game_import_test"
    "$T/game_import_test" "$T/sub" "$T/work/sub.iso" "$T/sub_full.iso" "$T/work"
    rm -rf "$T"
fi
