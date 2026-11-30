# One run of station against a plain HTTP CUPS server offering an update with
# a signature. test.sh prepares the files for each case and calls this once
# per case:
#
#   python test.py valid      the signature verifies, so the update runs
#   python test.py tampered   a byte of the signature is flipped
#   python test.py offcurve   the signing key's point isn't on P-256
#
# The run ends after station's second CUPS query. Exit status 0 when station
# logged what the case expects, 1 otherwise. test.sh checks whether the update
# ran.

import os
import re
import sys
import asyncio
from asyncio import subprocess

import logging
logger = logging.getLogger('test4a-cups-sig')

import tcutils as tu
import testutils as tstu


CASE = sys.argv[1]
TIMEOUT = 40
STATION_ARGS = ['station', '-p', '--temp', './_shome', '-h', './_shome']

VERIFIED   = rb'ECDSA key#0 -> VERIFIED'
BAD_SIG    = rb'ECDSA key#0 -> NOT verified \(ECP - The signature is not valid\)'
BAD_KEY    = rb'ECDSA key#0 -> NOT verified \(ECP - Invalid private or public key\)'
NO_KEY     = rb'No key could verify signature'

EXPECT = {
    'valid':    ([VERIFIED],          [rb'NOT verified', NO_KEY]),
    'tampered': ([BAD_SIG, NO_KEY],   [VERIFIED]),
    'offcurve': ([BAD_KEY, NO_KEY],   [VERIFIED]),
}

station = None
finishing = False
lines = []


async def finish(status:int, why:str) -> None:
    global finishing
    if finishing:
        return
    finishing = True
    if station and station.returncode is None:
        station.terminate()
        try:
            await asyncio.wait_for(station.wait(), 5)
        except asyncio.TimeoutError:
            station.kill()
    if status == 0:
        status, why = check_log()
    logger.info('%s (%s): %s', 'PASS' if status == 0 else 'FAIL', CASE, why)
    sys.stdout.flush()
    sys.stderr.flush()
    os._exit(status)


def check_log():
    want, refuse = EXPECT[CASE]
    for rex in want:
        if not any(re.search(rex, l) for l in lines):
            return (1, 'missing: %s' % rex.decode())
    for rex in refuse:
        if any(re.search(rex, l) for l in lines):
            return (1, 'unexpected: %s' % rex.decode())
    # PSA crypto, when the mbedTLS build uses it, is set up once, and before
    # the update's hash starts. Over plain HTTP no TLS setup runs earlier.
    ver = next((l for l in lines if b'mbedTLS Ver' in l), b'')
    psa = [i for i,l in enumerate(lines) if b'PSA crypto initialised' in l]
    sig = next((i for i,l in enumerate(lines) if b'ECDSA key#' in l), None)
    if re.search(rb'mbedTLS Ver : 2\.', ver):
        if psa:
            return (1, 'PSA crypto initialised with mbedTLS 2.x')
    elif len(psa) != 1 or sig is None or psa[0] > sig:
        return (1, 'expected one "PSA crypto initialised" before the signature check, found %d' % len(psa))
    return (0, 'station logged what the case expects')


async def watch_station_log(stream) -> None:
    # Station logs to stderr. Pass it through and keep it for the checks, and
    # keep reading while finish() stops station.
    while True:
        line = await stream.readline()
        if not line:
            break
        sys.stderr.buffer.write(line)
        sys.stderr.flush()
        lines.append(line)


class TestCups(tu.Cups):
    qcnt = 0

    def on_response(self, *args) -> bytes:
        body = super().on_response(*args)
        self.qcnt += 1
        if self.qcnt == 2:
            # Leave time for the first response's update to finish
            asyncio.get_running_loop().call_later(
                2, lambda: asyncio.ensure_future(finish(0, 'two CUPS queries answered')))
        return body


async def test_start():
    global station
    cups = TestCups(homedir='_cups', tcdir='_cups')
    await cups.start_server()
    await asyncio.sleep(0.3)
    station = await subprocess.create_subprocess_exec(*STATION_ARGS, stderr=subprocess.PIPE)
    asyncio.ensure_future(watch_station_log(station.stderr))
    asyncio.get_running_loop().call_later(
        TIMEOUT, lambda: asyncio.ensure_future(finish(1, 'timeout after %ds' % TIMEOUT)))


tstu.setup_logging()

tstu.run_forever(test_start())
