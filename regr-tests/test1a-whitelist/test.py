# Uplinks against 20-entry whitelists in station.conf, of which station keeps
# the first 16. A data uplink whose NetID is entry 2 and a join request whose
# DevEUI OUI is entry 2 must reach the LNS. Those matching only entry 18 must
# be filtered, with the reason in station.log.

import os
import re
import struct
import asyncio
from asyncio import subprocess

import logging
logger = logging.getLogger('test1a-whitelist')

import tcutils as tu
import simutils as su
import testutils as tstu


station = None
infos = None
muxs = None
sim = None

NETID_KEPT    = 0x000013    # entry 2 of whitelist_netids
NETID_DROPPED = 0x00002A    # entry 18
OUI_KEPT      = 0x0016C0    # entry 2 of whitelist_ouis
OUI_DROPPED   = 0xA84041    # entry 18

def devaddr_for(netid:int) -> int:
    # A type 0 DevAddr starts with a 0 bit, followed by the 6-bit NwkID,
    # which for type 0 is the whole NetID.
    return ((netid & 0x3F) << 25) | 0x000123

def deveui_for(oui:int) -> int:
    return (oui << 40) | 0x01

def make_jreq(deveui:int, devnonce:int) -> bytes:
    # MHDR, JoinEUI, DevEUI, DevNonce, MIC
    return struct.pack('<BQQHi', su.FrmType.JREQ, 0x0102030405060708, deveui, devnonce, 1)

def eui_str(eui:int) -> str:
    return '-'.join('%02X' % b for b in eui.to_bytes(8, 'big'))

ADDR_KEPT    = devaddr_for(NETID_KEPT)
ADDR_DROPPED = devaddr_for(NETID_DROPPED)
EUI_KEPT     = deveui_for(OUI_KEPT)
EUI_DROPPED  = deveui_for(OUI_DROPPED)

# The last uplink is a kept one again. The radio hands frames on in order, so
# once it arrives every frame before it has been forwarded or filtered.
UPLINKS = [
    ('updf', su.makeDF(devaddr=ADDR_KEPT,    fcnt=1, port=1)),
    ('updf', su.makeDF(devaddr=ADDR_DROPPED, fcnt=2, port=1)),
    ('jreq', make_jreq(EUI_KEPT,    1)),
    ('jreq', make_jreq(EUI_DROPPED, 2)),
    ('updf', su.makeDF(devaddr=ADDR_KEPT,    fcnt=3, port=1)),
]
EXPECTED = [('updf', ADDR_KEPT, 1), ('jreq', eui_str(EUI_KEPT), 1), ('updf', ADDR_KEPT, 3)]

FILTERED = [
    re.compile(r'DevAddr=%08X with NetID=0x%06X filtered \(not in static whitelist\)' % (ADDR_DROPPED, NETID_DROPPED)),
    re.compile(r'DevEUI %s filtered \(not in static whitelist\)' % eui_str(EUI_DROPPED)),
]


class TestLgwSimServer(su.LgwSimServer):
    updf_task = None

    async def on_connected(self, lgwsim:su.LgwSim) -> None:
        if lgwsim.unitIdx == 0 and self.updf_task is None:
            self.updf_task = asyncio.ensure_future(self.send_uplinks())

    async def send_uplinks(self) -> None:
        try:
            await asyncio.sleep(2.0)
            lgwsim = self.units[0]
            for kind, frame in UPLINKS:
                logger.debug('LGWSIM: sending %s %s', kind, frame.hex())
                await lgwsim.send_rx(rps=(7,125), freq=868.1, frame=frame)
                await asyncio.sleep(0.5)
        except Exception as exc:
            logger.error('send_uplinks failed: %s', exc, exc_info=True)
            await muxs.testDone(1)


class TestMuxs(tu.Muxs):
    received = []

    async def testDone(self, status):
        global station
        if station:
            station.terminate()
            await station.wait()
            station = None
        os._exit(status)

    async def handle_updf(self, ws, msg):
        logger.debug('UPDF: DevAddr=%08X FCnt=%d', msg['DevAddr'] & 0xFFFFFFFF, msg['FCnt'])
        self.received.append(('updf', msg['DevAddr'] & 0xFFFFFFFF, msg['FCnt']))
        await self.check_done()

    async def handle_jreq(self, ws, msg):
        logger.debug('JREQ: DevEui=%s DevNonce=%d', msg['DevEui'], msg['DevNonce'])
        self.received.append(('jreq', msg['DevEui'], msg['DevNonce']))
        await self.check_done()

    async def check_done(self):
        if len(self.received) < len(EXPECTED):
            return
        if self.received != EXPECTED:
            logger.error('Uplinks at the LNS: %r\nexpected: %r', self.received, EXPECTED)
            await self.testDone(1)
        # Station writes its log from a thread of its own: give it a moment.
        for _ in range(50):
            with open('station.log') as f:
                log = f.read()
            missing = [p.pattern for p in FILTERED if not p.search(log)]
            if not missing:
                break
            await asyncio.sleep(0.1)
        if missing:
            logger.error('Not in station.log: %r', missing)
            await self.testDone(1)
        logger.info('Kept entries forwarded, ignored entries filtered')
        await self.testDone(0)


async def timeout():
    await asyncio.sleep(30)
    logger.error('Timeout. Uplinks at the LNS: %r', muxs.received)
    await muxs.testDone(1)


with open("tc.uri","w") as f:
    f.write('ws://localhost:6038')

async def test_start():
    global station, infos, muxs, sim
    infos = tu.Infos()
    muxs = TestMuxs()
    sim = TestLgwSimServer()

    await infos.start_server()
    await muxs.start_server()
    await sim.start_server()

    station_args = ['station','-p', '--temp', '.', '--log-file', 'station.log']
    station = await subprocess.create_subprocess_exec(*station_args)
    asyncio.ensure_future(timeout())

tstu.setup_logging()

tstu.run_forever(test_start())
