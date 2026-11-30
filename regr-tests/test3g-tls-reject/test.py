# Two TLS failures, each of which must be logged once with its reason.
#
#   client-refused     The server requires a client certificate from root A,
#                      and station presents one from root D. Station must log
#                      "TLS handshake failed" with mbedTLS's error text.
#                      Under TLS 1.3 (mbedTLS 3.x) station can finish its side
#                      of the handshake before the server's alert arrives; the
#                      alert then surfaces on the first read, as "Recv failed"
#                      with mbedTLS's text, and that is accepted too.
#
#                      The refusing server is openssl s_server, not the Python
#                      test servers. Python's asyncio TLS server drops the
#                      connection without sending the alert, so under TLS 1.3
#                      station would only see the connection close after a
#                      finished handshake, with no reason to log. A server
#                      that refuses a certificate sends the alert, and that
#                      is the case station has to report.
#   server-unverified  Station doesn't trust the server's certificate. Its
#                      existing verification line, which gives mbedTLS's
#                      verification details, must appear, and no second
#                      "TLS handshake failed" line for the same failure.

import os
import re
import sys
import time
import asyncio
from asyncio import subprocess

import logging
logger = logging.getLogger('test3g-tls-reject')

import tcutils as tu
import testutils as tstu


station = None
infos = None
muxs = None

mode = sys.argv[1]
assert mode in ('client-refused', 'server-unverified'), mode

HANDSHAKE_FAILED = re.compile(r'\[\d+\] TLS handshake failed: \S')
RECV_FAILED      = re.compile(r'Recv failed: \S')
UNVERIFIED       = re.compile(r'TLS server certificate verification failed: \S')
MBEDTLS_VERSION  = re.compile(r'mbedTLS Ver : (\d+)\.')


refuser = None


async def done(status):
    global station, refuser
    if station:
        station.terminate()
        await station.wait()
        station = None
    if refuser:
        refuser.kill()
        await refuser.wait()
        refuser = None
    os._exit(status)

async def start_refuser():
    # Ends the handshake with an alert when the client certificate doesn't
    # chain to the trust given here.
    global refuser
    refuser = await subprocess.create_subprocess_exec(
        'openssl', 's_server', '-quiet', '-accept', '6038',
        '-cert', 'infos-0.crt', '-key', 'infos-0.key', '-CAfile', 'infos-0.trust',
        '-Verify', '1', '-verify_return_error', '-www',
        stdout=open('s_server.log', 'w'), stderr=subprocess.STDOUT)
    deadline = time.monotonic() + 5
    while True:
        try:
            _, writer = await asyncio.open_connection('localhost', 6038)
            writer.close()
            return
        except OSError:
            if refuser.returncode is not None or time.monotonic() > deadline:
                logger.error('openssl s_server did not start, see s_server.log')
                await done(1)
            await asyncio.sleep(0.1)

def read_log() -> str:
    try:
        with open('station.log') as f:
            return f.read()
    except FileNotFoundError:
        return ''

async def watch():
    try:
        deadline = time.monotonic() + 15
        while time.monotonic() < deadline:
            await asyncio.sleep(0.2)
            log = read_log()
            m = MBEDTLS_VERSION.search(log)
            tls13_possible = m is not None and int(m.group(1)) >= 3
            if mode == 'client-refused':
                for pat in (HANDSHAKE_FAILED, RECV_FAILED if tls13_possible else None):
                    hit = pat and pat.search(log)
                    if hit:
                        logger.info('Found in station.log: %s', log[hit.start():log.find('\n', hit.start())])
                        await done(0)
            else:
                hit = UNVERIFIED.search(log)
                if hit:
                    logger.info('Found in station.log: %s', log[hit.start():log.find('\n', hit.start())])
                    # The handshake ends there: any second line would follow at once.
                    await asyncio.sleep(1.0)
                    if HANDSHAKE_FAILED.search(read_log()):
                        logger.error('A verification failure was logged twice')
                        await done(1)
                    await done(0)
        logger.error('No TLS failure line in station.log within 15s (%s)', mode)
        await done(1)
    except Exception as exc:
        logger.error('watch failed: %s', exc, exc_info=True)
        await done(1)


with open("tc.uri","w") as f:
    f.write('wss://localhost:6038')

async def test_start():
    global station, infos, muxs
    if os.path.exists('station.log'):
        os.unlink('station.log')
    if mode == 'client-refused':
        await start_refuser()
    else:
        infos = tu.Infos(muxsuri='wss://localhost:6039/router', tlsidentity='infos-0')
        muxs = tu.Muxs(tlsidentity='muxs-0')
        await infos.start_server()
        await muxs.start_server()

    station_args = ['station','-p', '--temp', '.']
    station = await subprocess.create_subprocess_exec(*station_args)
    asyncio.ensure_future(watch())

tstu.setup_logging()

tstu.run_forever(test_start())
