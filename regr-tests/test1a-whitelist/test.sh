#!/bin/bash
# station.conf lists 20 NetIDs and 20 OUIs, more than the 16 that fit.
# Station must keep the first 16 of each list, say how many it ignored, and
# never write past the arrays: the counts sit right after them in memory, so
# an overflow corrupts the filter itself. Under AddressSanitizer an overflow
# stops station at start-up.

# The self-tests alone take about 90s on a busy machine, and longer under
# AddressSanitizer, so the default 120s isn't enough for both stages.
timeout=${timeout:-300}
. ../testlib.sh

banner "20-entry whitelists: self-tests"
echo 'ws://localhost:6038' > tc.uri    # station refuses to start without a server URI
# station.conf logs to stderr, not to a file: with a log file, station reads
# its own stderr back through a pipe in its event loop, which the self-tests
# never return to, so their output would fill the pipe and block station.
set -o pipefail
STATION_SELFTESTS=1 station -p 2>&1 | tee selftests.log
set +o pipefail
for list in netids ouis; do
    if ! grep -q "whitelist_$list: 20 entries, kept 16, ignored 4" selftests.log; then
        echo "${R}No warning for whitelist_$list in selftests.log${X}"
        grep -i whitelist selftests.log || true
        exit 1
    fi
done
collect_gcda _selftests

banner "20-entry whitelists: uplinks for kept and ignored entries"
python test.py
collect_gcda
