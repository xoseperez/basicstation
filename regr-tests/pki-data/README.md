# Test PKI for the regression tests

**These keys secure nothing.** Every private key in this folder, including the
root keys `ca-*.key`, is published with the source. Use them only for the
regression tests, never on a gateway or a server.

## What is here

Four independent roots, each with the key types gateways meet in practice, so
the TLS and CUPS tests exercise RSA and EC side by side:

| Root | Root key | Leaves | Leaf keys | Modelled on |
|---|---|---|---|---|
| A (`ca-A.key`) | RSA 4096 | `muxs-0`, `infos-0` (servers), `tc-router-1` (client) | RSA 2048, PKCS#1 | TTN's trust (ISRG Root X1), AWS IoT Core client keys |
| B (`ca-B.key`) | EC P-256 | `cups-router-1`, `cups-router-2` (clients) | EC P-256, SEC1 | ChirpStack gateway certificates |
| C (`ca-C.key`) | EC P-384 | `cups-0` (server) | EC P-256, SEC1 | a server chain mixing curves |
| D (`ca-D.key`) | EC P-256 | `tc-router-2` (client) | EC P-256, SEC1 | |

- **Root copies:** each root certificate is also stored under the names the tests read: A as `muxs-0.ca`, `infos-0.ca` and `tc-router-1.ca`; B as `cups-router-1.ca` and `cups-router-2.ca`; C as `cups-0.ca`; D as `tc-router-2.ca`.
- **Server certificates** carry `subjectAltName=DNS:localhost` and `extendedKeyUsage=serverAuth`. Station checks the server name it connects to.
- **Client certificates** carry `extendedKeyUsage=clientAuth`.
- **Key forms:**
  - RSA keys are in PKCS#1 form (`RSA PRIVATE KEY`).
  - EC keys are in SEC1 form (`EC PRIVATE KEY`), with no `EC PARAMETERS` block. The test CUPS server sends only a file's first PEM block to station.

## Regenerating

```sh
./make-pki.sh           # new keys and certificates, valid for 3660 days
./check-expiry.sh       # fails if any certificate expires within 365 days
```

CI runs `check-expiry.sh`, so it fails a year before the set expires. Run
`make-pki.sh` then, and commit the whole folder: the tests compare checksums of
these files, so they must change together.
