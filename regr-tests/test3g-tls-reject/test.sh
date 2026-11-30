#!/bin/bash
# A TLS connection that fails must say why in station's log. Without that,
# a server refusing the gateway's client certificate shows only as reconnect
# back-off, and the owner can't tell it from a network problem.

. ../testlib.sh

# The server trusts root A only, and station presents a client certificate
# signed by root D.
rm -f tc.trust tc.crt tc.key tc-bak.*
ln -s ../pki-data/muxs-0.ca tc.trust
ln -s ../pki-data/tc-router-2.crt tc.crt
ln -s ../pki-data/tc-router-2.key tc.key
python test.py client-refused
banner "server refuses the client certificate: done"
collect_gcda _client_refused

# Station trusts root B, which didn't sign the server's certificate.
rm -f tc.trust tc.crt tc.key tc-bak.*
ln -s ../pki-data/cups-router-1.ca tc.trust
ln -s ../pki-data/tc-router-1.crt tc.crt
ln -s ../pki-data/tc-router-1.key tc.key
python test.py server-unverified
banner "server certificate fails verification: done"
collect_gcda _server_unverified
