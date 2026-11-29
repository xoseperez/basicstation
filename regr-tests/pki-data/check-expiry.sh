#!/bin/bash
# Fail if any certificate in this folder expires within the given number of
# days (default 365), and name each one. CI runs it so the test PKI is
# regenerated well before the TLS and CUPS tests start failing on it.
#
# Usage: ./check-expiry.sh [days]
set -uo pipefail
cd "$(dirname "$0")"

DAYS=${1:-365}
failed=0
for f in *.ca *.crt; do
    if ! openssl x509 -in "$f" -noout -checkend $((DAYS * 86400)) >/dev/null; then
        echo "EXPIRES within $DAYS days: $f ($(openssl x509 -in "$f" -noout -enddate))"
        failed=1
    fi
done
if [[ $failed -ne 0 ]]; then
    echo "Regenerate the test PKI with regr-tests/pki-data/make-pki.sh" >&2
    exit 1
fi
echo "All certificates are valid for at least $DAYS more days"
