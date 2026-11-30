#!/usr/bin/env bash
# e2e_host.sh — runs tests/native/e2e_test against tests/mock_ipp.py.
# Scenarios: happy (3 pages), half-dead (printer stops mid-run),
# dead (nothing listening), soak (100 pages). Asserts on the engine exit
# code AND the mock's report line (pages, violations, black pixels).
set -u
ROOT=$(cd "$(dirname "$0")/.." && pwd)
BUILD=${1:-$ROOT/build-host}
BIN=$BUILD/tests/native/e2e_test
MOCK=$ROOT/tests/mock_ipp.py
PORT=${IW_E2E_PORT:-18631}
LOG=$(mktemp)
trap 'rm -f "$LOG"' EXIT

[ -x "$BIN" ] || { echo "e2e_host: missing $BIN (build first)" >&2; exit 1; }

fails=0

start_mock() { # port expect_pages
    python3 "$MOCK" --port "$1" --expect-pages "$2" >"$LOG" 2>&1 &
    MOCK_PID=$!
    for _ in $(seq 1 50); do
        grep -q "listening" "$LOG" 2>/dev/null && return 0
        kill -0 $MOCK_PID 2>/dev/null || return 1
        sleep 0.1
    done
    return 1
}

wait_mock() { # expected_exit
    wait $MOCK_PID
    local rc=$?
    [ "$rc" = "$1" ] || { echo "  mock exited $rc (expected $1)"; return 1; }
    return 0
}

check_report() { # pages black_min [nonwhite_min] [cmy_min]
    local want_pages=$1 want_black=$2 want_nonwhite=${3:-0} want_cmy=${4:-0}
    local line
    line=$(grep "^report:" "$LOG" | tail -1)
    [ -n "$line" ] || { echo "  no report line"; return 1; }
    echo "  $line"
    local got_pages got_black got_viol got_nonwhite got_cmy
    got_pages=$(echo "$line" | sed -n 's/.*pages=\([0-9]*\).*/\1/p')
    got_black=$(echo "$line" | sed -n 's/.*black_px=\([0-9]*\).*/\1/p')
    got_nonwhite=$(echo "$line" | sed -n 's/.*nonwhite_px=\([0-9]*\).*/\1/p')
    got_cmy=$(echo "$line" | sed -n 's/.*cmy_px=\([0-9]*\).*/\1/p')
    got_viol=$(echo "$line" | sed -n 's/.*violations=\([0-9]*\)/\1/p')
    [ "$got_viol" = "0" ] || { echo "  violations=$got_viol"; return 1; }
    [ "$got_pages" = "$want_pages" ] || { echo "  pages=$got_pages want $want_pages"; return 1; }
    [ "$got_black" -ge "$want_black" ] || { echo "  black_px=$got_black want >= $want_black"; return 1; }
    [ "$got_nonwhite" -ge "$want_nonwhite" ] || { echo "  nonwhite_px=$got_nonwhite want >= $want_nonwhite"; return 1; }
    [ "$got_cmy" -ge "$want_cmy" ] || { echo "  cmy_px=$got_cmy want >= $want_cmy"; return 1; }
    return 0
}

scenario() { # name
    echo "== $1"
}

# --- happy: 3 pages, all accepted ------------------------------------------
scenario "happy: 3 pages -> mock"
if start_mock $PORT 3; then
    if "$BIN" --uri "ipp://127.0.0.1:$PORT/" --pages 3; then
        wait_mock 0 && check_report 3 10000 || fails=$((fails+1))
    else
        echo "  e2e_test failed"; kill $MOCK_PID 2>/dev/null; wait $MOCK_PID 2>/dev/null
        cat "$LOG"; fails=$((fails+1))
    fi
else
    echo "  mock failed to start"; cat "$LOG"; fails=$((fails+1))
fi

# --- half-dead: mock stops after 2 of 5 pages -------------------------------
scenario "half-dead: mock exits after 2 pages of 5"
P2=$((PORT+1))
if start_mock $P2 2; then
    if "$BIN" --uri "ipp://127.0.0.1:$P2/" --pages 5 --tolerate-failures --dpi 240; then
        wait_mock 0 && check_report 2 10000 || fails=$((fails+1))
    else
        echo "  e2e_test failed (expected graceful degradation)"
        kill $MOCK_PID 2>/dev/null; wait $MOCK_PID 2>/dev/null; fails=$((fails+1))
    fi
else
    echo "  mock failed to start"; fails=$((fails+1))
fi

# --- dead: nothing listening -------------------------------------------------
scenario "dead: connect refused"
P3=$((PORT+2))
if "$BIN" --uri "ipp://127.0.0.1:$P3/" --pages 2 --expect-all-failures; then
    echo "  ok (engine survived dead endpoint)"
else
    echo "  e2e_test failed"; fails=$((fails+1))
fi

# --- soak: 100 pages ----------------------------------------------------------
scenario "soak: 100 pages"
P4=$((PORT+3))
if start_mock $P4 100; then
    if "$BIN" --uri "ipp://127.0.0.1:$P4/" --pages 100 --dpi 240; then
        wait_mock 0 && check_report 100 10000 || fails=$((fails+1))
    else
        echo "  e2e_test failed"; kill $MOCK_PID 2>/dev/null; wait $MOCK_PID 2>/dev/null
        cat "$LOG"; fails=$((fails+1))
    fi
else
    echo "  mock failed to start"; fails=$((fails+1))
fi

# --- color: srgb24 document with CMY ribbon colors --------------------------
scenario "color: 2 srgb24 pages -> mock"
P5=$((PORT+4))
if start_mock $P5 2; then
    if "$BIN" --uri "ipp://127.0.0.1:$P5/" --pages 2 --color; then
        wait_mock 0 && check_report 2 4000 4000 4000 || fails=$((fails+1))
    else
        echo "  e2e_test failed"; kill $MOCK_PID 2>/dev/null; wait $MOCK_PID 2>/dev/null
        cat "$LOG"; fails=$((fails+1))
    fi
else
    echo "  mock failed to start"; cat "$LOG"; fails=$((fails+1))
fi

if [ $fails -eq 0 ]; then echo "e2e_host: all scenarios passed"; exit 0
else echo "e2e_host: $fails scenario(s) failed"; exit 1; fi
