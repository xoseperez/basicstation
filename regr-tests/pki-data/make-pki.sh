#!/bin/bash
# Regenerate the regression tests' certificates and keys in this folder.
#
# Four independent roots, each with the key types a gateway meets in the field,
# so the TLS and CUPS tests cover RSA and EC side by side:
#   A  RSA 4096 root (like TTN's ISRG Root X1), RSA 2048 leaves in PKCS#1 form
#      (like AWS IoT Core client keys): muxs-0, infos-0, tc-router-1
#   B  EC P-256 root and leaves in SEC1 form (like ChirpStack gateway
#      certificates): cups-router-1, cups-router-2
#   C  EC P-384 root signing a P-256 server leaf: cups-0
#   D  EC P-256 root and leaf: tc-router-2
# Each root is also written under the name every test expects for it, so no
# test has to change when the set is regenerated.
#
# Usage: ./make-pki.sh [days]     (default 3660, about ten years)
set -euo pipefail
cd "$(dirname "$0")"

DAYS=${1:-3660}
ORG="/O=Basic Station regression tests"
TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT

ossl() { openssl "$@" 2>"$TMP/err" || { cat "$TMP/err" >&2; exit 1; }; }

# RSA keys stay in the traditional PKCS#1 form: the CUPS test sends them to
# station as DER, and their two-byte length (0x82) is a form station parses.
rsakey() { ossl genrsa -traditional -out "$1" "$2"; }
# EC keys without the EC PARAMETERS block: the test CUPS server sends only the
# first PEM block of a key file, and that must be the key itself.
eckey() { ossl ecparam -name "$2" -genkey -noout -out "$1"; }
serial() { echo "0x$(openssl rand -hex 8)"; }

# root <letter> <key type> <key size or curve> <digest> <names...>
root() {
    local id=$1 type=$2 size=$3 md=$4; shift 4
    local key=ca-$id.key
    if [[ $type == rsa ]]; then rsakey "$key" "$size"; else eckey "$key" "$size"; fi
    cat >"$TMP/ca.ext" <<EOF
basicConstraints=critical,CA:TRUE
keyUsage=critical,keyCertSign,cRLSign
subjectKeyIdentifier=hash
EOF
    ossl req -x509 -new -key "$key" -"$md" -days "$DAYS" -set_serial "$(serial)" \
        -subj "$ORG/CN=Test Root $id" -extensions v3_ca -config <(printf '[req]\ndistinguished_name=dn\n[dn]\n[v3_ca]\n'; cat "$TMP/ca.ext") \
        -out "$TMP/ca-$id.crt"
    for name in "$@"; do cp "$TMP/ca-$id.crt" "$name.ca"; done
}

# leaf <root letter> <name> <CN> <server|client> <key type> <key size or curve> <digest>
leaf() {
    local id=$1 name=$2 cn=$3 role=$4 type=$5 size=$6 md=$7
    if [[ $type == rsa ]]; then
        rsakey "$name.key" "$size"
        local ku="critical,digitalSignature,keyEncipherment"
    else
        eckey "$name.key" "$size"
        local ku="critical,digitalSignature"
    fi
    {
        echo "basicConstraints=critical,CA:FALSE"
        echo "keyUsage=$ku"
        echo "subjectKeyIdentifier=hash"
        echo "authorityKeyIdentifier=keyid"
        if [[ $role == server ]]; then
            echo "extendedKeyUsage=serverAuth"
            echo "subjectAltName=DNS:localhost"
        else
            echo "extendedKeyUsage=clientAuth"
        fi
    } >"$TMP/leaf.ext"
    ossl req -new -key "$name.key" -subj "$ORG/CN=$cn" -out "$TMP/$name.csr"
    ossl x509 -req -in "$TMP/$name.csr" -CA "$TMP/ca-$id.crt" -CAkey "ca-$id.key" -"$md" \
        -set_serial "$(serial)" -days "$DAYS" -extfile "$TMP/leaf.ext" -out "$name.crt"
}

root A rsa 4096      sha256 muxs-0 infos-0 tc-router-1
root B ec prime256v1 sha256 cups-router-1 cups-router-2
root C ec secp384r1  sha384 cups-0
root D ec prime256v1 sha256 tc-router-2

leaf A muxs-0        muxs-::0   server rsa 2048       sha256
leaf A infos-0       infos-::0  server rsa 2048       sha256
leaf A tc-router-1   router-::1 client rsa 2048       sha256
leaf B cups-router-1 router-::1 client ec prime256v1  sha256
leaf B cups-router-2 router-::2 client ec prime256v1  sha256
leaf C cups-0        cups-::0   server ec prime256v1  sha384
leaf D tc-router-2   router-::2 client ec prime256v1  sha256

chmod 644 ./*.ca ./*.crt ./*.key
echo "Regenerated the test PKI, valid for $DAYS days:"
for f in *.crt; do
    printf '  %-18s %s\n' "$f" "$(openssl x509 -in "$f" -noout -enddate)"
done
