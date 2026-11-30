#!/bin/bash
# The signature check on a CUPS update, over plain HTTP: a valid signature
# runs the update; a tampered signature and a signing key whose point isn't on
# P-256 are both refused, each with mbedTLS's reason, and the update doesn't
# run. The update, its signature and the signing key are test4-cups's.

function cleanup () {
    default_cleanup
    rm -f /tmp/update.bin*
}

timeout=200

. ../testlib.sh

FIX=../test4-cups
export UPDTEST=$$

setup () {
    killall -q station || true
    rm -rf _shome _cups /tmp/update.bin*
    mkdir -p _shome _cups
    cp station.conf slave-0.conf _shome/
    echo v0 > _shome/version.txt
    echo -n 'http://localhost:6040' > _shome/cups.uri
    cp $FIX/sig-0.key _shome/
    cp $FIX/v1.bin $FIX/v1.bin.sig-0 $FIX/sig-0.key _cups/
    echo '{"cupsUri": "http://localhost:6040", "version": "v1"}' > _cups/cups-router-1.cfg
}

# Flip one byte inside the signature's r value, keeping its DER structure
tamper_signature () {
    python3 - _cups/v1.bin.sig-0 <<'EOF'
import sys
fn = sys.argv[1]
sig = bytearray(open(fn, 'rb').read())
sig[10] ^= 0x01
open(fn, 'wb').write(sig)
EOF
}

# Change the signing key's Y so the point is off the curve. The key is
# station's and the server's copy alike, so the key CRCs still match and the
# server still sends the signature.
key_off_curve () {
    python3 - _cups/sig-0.key _shome/sig-0.key <<'EOF'
import sys
p = 2**256 - 2**224 + 2**192 + 2**96 - 1
b = 0x5ac635d8aa3a93e7b3ebbd55769886bc651d06b0cc53b0f63bce3c3e27d2604b
def on_curve(k):
    x = int.from_bytes(k[:32], 'big')
    y = int.from_bytes(k[32:], 'big')
    return (y*y - (x**3 - 3*x + b)) % p == 0
key = bytearray(open(sys.argv[1], 'rb').read())
assert on_curve(key), 'the original signing key should be on the curve'
key[63] ^= 0x01
assert not on_curve(key)
for fn in sys.argv[1:]:
    open(fn, 'wb').write(key)
print('signing key Y changed: point on P-256: %s' % on_curve(key))
EOF
}

run_case () {   # case, whether the update must run
    banner "Signature case: $1"
    python test.py $1 || { echo "${R}FAILED: $1: station's log${X}"; exit 1; }
    if [[ $2 == runs ]]; then
        [[ "$(cat _shome/updtest.txt 2>/dev/null)" == "$UPDTEST" ]] || { echo "${R}FAILED: $1: the update didn't run${X}"; exit 1; }
    else
        [[ ! -e _shome/updtest.txt ]] || { echo "${R}FAILED: $1: the update ran${X}"; exit 1; }
    fi
    echo "${G}$1: ok${X}"
}

setup
run_case valid runs

setup
tamper_signature
run_case tampered blocked

setup
key_off_curve
run_case offcurve blocked

collect_gcda ""
banner "All signature cases passed (${TEST_VARIANT})"
