# One run of station against TLS servers that require a client certificate.
# test.sh prepares the files for each case and calls this once per case.
#
#   python test.py file      station reads its client key from _shome/tc.key
#   python test.py cups      the key arrives as DER in a TC credential set over
#                            CUPS (plain HTTP), and station connects with it
#   python test.py cups-bad  the credential set's key has a malformed DER
#                            length: station must refuse the set and say why
#
# Exit status 0 when the case passes, 1 when it fails or times out.

import os
import re
import sys
import asyncio
from asyncio import subprocess

import logging
logger = logging.getLogger('test3e-key-formats')

import tcutils as tu
import simutils as su
import testutils as tstu


MODE = sys.argv[1]
TIMEOUT = 25
STATION_ARGS = ['station', '-p', '--temp', './_shome', '-h', './_shome']

# Station's line for a credential set it refuses because a DER length is bad
REFUSED = re.compile(rb'Failed to parse tc credentials: bad DER length for key at offset \d+')
# Station's line when mbedTLS can't parse the client key
KEY_ERROR = re.compile(rb'Parsing key')

station = None
finishing = False


async def finish(status:int, why:str) -> None:
    global finishing
    if finishing:
        return
    finishing = True
    logger.info('%s (%s): %s', 'PASS' if status == 0 else 'FAIL', MODE, why)
    if station and station.returncode is None:
        station.terminate()
        try:
            await asyncio.wait_for(station.wait(), 5)
        except asyncio.TimeoutError:
            station.kill()
    sys.stdout.flush()
    sys.stderr.flush()
    os._exit(status)


async def watch_station_log(stream) -> None:
    # Station logs to stderr. Pass it through, and watch for the lines a case
    # ends on. Keep reading while finish() stops station, so a full pipe can't
    # block its exit.
    while True:
        line = await stream.readline()
        if not line:
            break
        sys.stderr.buffer.write(line)
        sys.stderr.flush()
        if MODE == 'cups-bad' and REFUSED.search(line):
            asyncio.ensure_future(finish(0, 'station refused the credential set'))
        elif MODE != 'cups-bad' and KEY_ERROR.search(line):
            asyncio.ensure_future(finish(1, 'station could not parse its key'))


class TestMuxs(tu.Muxs):
    async def handle_version(self, ws, msg):
        await super().handle_version(ws, msg)
        if MODE in ('file', 'cups'):
            # The server requires a client certificate, so the handshake only
            # completes if station signed with the key under test.
            await finish(0, 'station connected with its client certificate')


async def test_start():
    global station
    sim = su.LgwSimServer(path='_shome/spidev')
    infos = tu.Infos(muxsuri='wss://localhost:6039/router', homedir='_tc', tlsidentity='infos-0')
    muxs = TestMuxs(homedir='_tc', tlsidentity='muxs-0')
    await sim.start_server()
    await infos.start_server()
    await muxs.start_server()
    if MODE != 'file':
        cups = tu.Cups(homedir='_cups', tcdir='_tc')
        await cups.start_server()
    await asyncio.sleep(0.3)
    station = await subprocess.create_subprocess_exec(*STATION_ARGS, stderr=subprocess.PIPE)
    asyncio.ensure_future(watch_station_log(station.stderr))
    asyncio.get_running_loop().call_later(
        TIMEOUT, lambda: asyncio.ensure_future(finish(1, 'timeout after %ds' % TIMEOUT)))


tstu.setup_logging()

tstu.run_forever(test_start())
