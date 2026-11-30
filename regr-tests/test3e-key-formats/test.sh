#!/bin/bash
# Station's TLS client key in each form a gateway meets: PKCS#1 RSA, PKCS#8
# RSA, SEC1 EC and PKCS#8 EC. Each key is used from a PEM file, from a DER file
# and, as DER, from a TC credential set sent over CUPS. The servers require a
# client certificate, so a case passes only if station signs with the key.
#
# Then credential sets whose key has a malformed DER length: station must
# refuse them, write no temporary file and leave its active set as it was.

timeout=300

. ../testlib.sh

PKI=../pki-data
K=_keys
KEYS="rsa-pkcs1 rsa-pkcs8 ec-sec1 ec-pkcs8"
RESULTS=()
FAILS=0

fail () {
    echo "${R}FAILED: $*${X}"
    exit 1
}

# Record a case's outcome. Every case runs, so a failing run still shows which
# forms work.
result () {   # key, form, outcome, ok|FAIL
    RESULTS+=("$(printf '%-4s  %-14s %-4s %s' "$4" "$1" "$2" "$3")")
    if [[ $4 != ok ]]; then
        echo "${R}FAILED: $1 $2: $3${X}"
        FAILS=$((FAILS+1))
    fi
}

hdr () {
    od -An -tx1 -N "${2:-4}" "$1" | sed 's/^ //'
}

make_keys () {
    rm -rf $K && mkdir -p $K
    openssl genrsa -traditional -out $K/rsa-pkcs1.pem 2048 2>/dev/null
    openssl pkcs8 -topk8 -nocrypt -in $K/rsa-pkcs1.pem -out $K/rsa-pkcs8.pem
    openssl ecparam -name prime256v1 -genkey -noout -out $K/ec-sec1.pem
    openssl pkcs8 -topk8 -nocrypt -in $K/ec-sec1.pem -out $K/ec-pkcs8.pem
    for k in $KEYS; do
        # The DER form is the PEM body: the same bytes the test CUPS server sends
        sed '/^-----/d' $K/$k.pem | base64 -d > $K/$k.der
    done
    # A client certificate per key pair, from Root A, which the servers trust
    for t in rsa ec; do
        openssl req -new -key $K/$t-pkcs8.pem -subj "/O=Basic Station regression tests/CN=router-::1" -out $K/$t.csr
        openssl x509 -req -in $K/$t.csr -CA $PKI/tc-router-1.ca -CAkey $PKI/ca-A.key -sha256 -days 2 \
            -set_serial "0x$(openssl rand -hex 8)" -extfile <(echo extendedKeyUsage=clientAuth) \
            -out $K/$t.crt 2>/dev/null
    done
    # Malformed keys: an indefinite length, a three-byte length, and a length
    # that runs past the end of the credential set
    badkey bad-indefinite '\x30\x80\x02\x01\x00\x00\x00'
    badkey bad-3byte      '\x30\x83\x00\x00\x03\x02\x01\x00'
    badkey bad-overrun    '\x30\x82\x7f\xff\x02\x01\x00'

    # The cases must cover the three DER length forms of a key: short, 0x81, 0x82
    echo "DER headers of the keys under test:"
    for k in $KEYS bad-indefinite bad-3byte bad-overrun; do
        [[ -f $K/$k.der ]] || sed '/^-----/d' $K/$k.pem | base64 -d > $K/$k.der
        printf '  %-15s %s  (%d bytes)\n' $k "$(hdr $K/$k.der)" $(stat -c %s $K/$k.der)
    done
    [[ "$(hdr $K/ec-sec1.der 2)" == "30 77" ]]     || fail "SEC1 P-256 key isn't in short form"
    [[ "$(hdr $K/ec-pkcs8.der 3)" == "30 81 87" ]] || fail "PKCS#8 P-256 key doesn't use 0x81"
    [[ "$(hdr $K/rsa-pkcs1.der 2)" == "30 82" ]]   || fail "RSA key doesn't use 0x82"
}

badkey () {
    { echo "-----BEGIN PRIVATE KEY-----"
      printf "$2" | base64
      echo "-----END PRIVATE KEY-----"; } > $K/$1.pem
}

certof () {
    echo $K/${1%%-*}.crt
}

# Server side: infos and muxs present Root A certificates and require a client
# certificate from Root A. The CUPS server reads station's TC set from _tc.
setup () {
    killall -q station || true
    rm -rf _shome _tc _cups
    mkdir -p _shome _tc _cups
    cp station.conf slave-0.conf _shome/
    echo v0 > _shome/version.txt
    cp $PKI/{muxs,infos}-0.{crt,key} _tc/
    cp $PKI/tc-router-1.ca _tc/infos-0.trust
    cp $PKI/tc-router-1.ca _tc/muxs-0.trust
}

setup_cups () {
    echo -n 'http://localhost:6040' > _shome/cups.uri
    cp $PKI/muxs-0.ca _tc/tc.ca
    cat > _cups/cups-router-1.cfg <<EOF
{"cupsUri": "http://localhost:6040", "tcUri": "wss://localhost:6038"}
EOF
}

file_case () {   # key, pem|der
    setup
    echo -n 'wss://localhost:6038' > _shome/tc.uri
    cp $PKI/muxs-0.ca _shome/tc.trust
    cp $(certof $1) _shome/tc.crt
    cp $K/$1.$2 _shome/tc.key
    banner "$1 key from a ${2^^} file"
    if python test.py file; then
        result $1 ${2^^} "from a file: connected" ok
    else
        result $1 ${2^^} "from a file: no connection" FAIL
    fi
}

cups_case () {   # key
    setup
    setup_cups
    cp $(certof $1) _tc/tc-router-1.crt
    cp $K/$1.pem _tc/tc-router-1.key
    banner "$1 key over CUPS"
    if ! python test.py cups; then
        result $1 DER "over CUPS: no connection" FAIL
    elif ! cmp -s _shome/tc.key $K/$1.der; then
        result $1 DER "over CUPS: station's tc.key isn't the DER that was sent" FAIL
    else
        result $1 DER "over CUPS: connected, key header $(hdr _shome/tc.key)" ok
    fi
}

bad_case () {    # malformed key
    setup
    setup_cups
    # A working active set, which the refused update must leave alone
    echo -n 'wss://localhost:6038' > _shome/tc.uri
    cp $PKI/muxs-0.ca _shome/tc.trust
    cp $PKI/tc-router-1.crt _shome/tc.crt
    cp $PKI/tc-router-1.key _shome/tc.key
    mkdir -p _shome/active && cp _shome/tc.{uri,trust,crt,key} _shome/active/
    cp $PKI/tc-router-1.crt _tc/tc-router-1.crt
    cp $K/$1.pem _tc/tc-router-1.key
    banner "$1 key in a CUPS credential set"
    local refused=0 changed=""
    python test.py cups-bad && refused=1
    killall -q station || true
    sleep 0.5
    ls -l _shome/tc-temp.* 2>/dev/null || true
    for f in uri trust crt key; do
        cmp -s _shome/tc.$f _shome/active/tc.$f || changed="$changed tc.$f"
    done
    if [[ $refused != 1 ]]; then
        result $1 DER "over CUPS: no bad-length refusal line" FAIL
    elif ls _shome/tc-temp.* >/dev/null 2>&1; then
        result $1 DER "over CUPS: refused, but a tc-temp.* file was written" FAIL
    elif [[ -n $changed ]]; then
        result $1 DER "over CUPS: refused, but the active set changed:$changed" FAIL
    else
        result $1 DER "over CUPS: refused (header $(hdr $K/$1.der)), no tc-temp.*, active set unchanged" ok
    fi
}

make_keys

for k in $KEYS; do
    file_case $k pem
    file_case $k der
done
for k in $KEYS; do
    cups_case $k
done
for k in bad-indefinite bad-3byte bad-overrun; do
    bad_case $k
done

collect_gcda ""

banner "Key format results (${TEST_VARIANT})"
printf '  %s\n' "${RESULTS[@]}"
if [[ $FAILS != 0 ]]; then
    echo "${R}$FAILS case(s) failed${X}"
    exit 1
fi
