# EU868 duty cycle, end to end, with Class C downlinks at SF12/125 kHz.
#
#   enforce     Band L (865-868 MHz, 1 %) takes 36 s of airtime in the hour,
#               so fifteen 51-byte frames on 867.1 MHz go out and the
#               sixteenth is refused. Band Q (869.7-870 MHz) has a budget of
#               its own, so 869.8 MHz still goes out. Band N (868.7-869.2 MHz,
#               0.1 %) takes two 20-byte frames on 868.9 MHz and refuses the
#               third. 868.65 MHz is in no band and is refused. Then the muxs
#               closes the connection: after station reconnects and gets a new
#               router_config, band N is still spent.
#   nodc-conf   nodc from station.conf: four 20-byte frames on 868.9 MHz, past
#               band N's budget, all go out, and 868.65 MHz is still refused.
#   nodc-rconf  The same with nodc from router_config.
#
# Airtimes are station's own: SF12/125 kHz, an 8-symbol preamble and no CRC,
# which is what station sends a downlink with unless told to add one.

import os
import re
import sys
import time
import json
import asyncio
from asyncio import subprocess

import logging
logger = logging.getLogger('test3e-dutycycle')

import tcutils as tu
import simutils as su
import testutils as tstu


AIR51 = 2.302099   # s, 51 bytes
AIR20 = 1.318996   # s, 20 bytes

mode = sys.argv[1] if len(sys.argv) > 1 else 'enforce'
assert mode in ('enforce', 'nodc-conf', 'nodc-rconf'), mode

station = None
infos = None
muxs = None
sim = None


def read_log() -> str:
    try:
        with open('station.log') as f:
            return f.read()
    except FileNotFoundError:
        return ''


class TestMuxs(tu.Muxs):
    seqno = 0
    conns = 0
    txed = None
    ev = None
    reconnected = None

    async def testDone(self, status):
        global station
        if station:
            station.terminate()
            await station.wait()
            station = None
        logger.info('%s: %s', mode, 'PASSED' if status == 0 else 'FAILED (%d)' % status)
        os._exit(status)

    def get_router_config(self):
        rconf = { **self.router_config, 'MuxTime': time.time() }
        if mode == 'nodc-rconf':
            rconf['nodc'] = True
        return rconf

    async def handle_connection(self, ws):
        self.conns += 1
        if self.conns == 1:
            self.txed = []
            self.ev = asyncio.Event()
            self.reconnected = asyncio.Event()
            asyncio.ensure_future(self.run())
        else:
            self.reconnected.set()
        await super().handle_connection(ws)

    async def handle_dntxed(self, ws, msg):
        self.txed.append(msg['seqno'])
        self.ev.set()

    async def send(self, freq, plen):
        seqno = self.seqno
        self.seqno += 1
        dnmsg = {
            'msgtype' : 'dnmsg',
            'dC'      : 2,          # device class C
            'dnmode'  : 'dn',
            'priority': 0,
            'RxDelay' : 0,
            'RX2DR'   : 0,          # SF12/125 kHz
            'RX2Freq' : int(freq*1e6),
            'DevEui'  : '00-00-00-00-11-00-00-01',
            'seqno'   : seqno,
            'MuxTime' : time.time(),
            'rctx'    : 0,
            'pdu'     : bytes(range(plen)).hex(),
        }
        await self.ws.send(json.dumps(dnmsg))
        return seqno

    async def expect_sent(self, freq, plen, air):
        # Sent once the previous frame is off the air: a Class C frame that
        # collides with the one on air would be refused for that instead
        seqno = await self.send(freq, plen)
        deadline = time.monotonic() + 5.0
        while seqno not in self.txed:
            self.ev.clear()
            try:
                await asyncio.wait_for(self.ev.wait(), max(0.1, deadline - time.monotonic()))
            except asyncio.TimeoutError:
                raise AssertionError('diid=%d on %.3f MHz (%d bytes) was not sent' % (seqno, freq, plen))
        await asyncio.sleep(air + 0.2)
        return seqno

    async def expect_refused(self, freq, plen, why):
        # A refused Class C frame tries its backoff times at once, then gives
        # up with "unable to place frame". Its reason is logged at VERBOSE.
        seqno = await self.send(freq, plen)
        unable = re.compile(r'diid=%d \[ant#0\] - unable to place frame' % seqno)
        reason = re.compile(r'diid=%d \[ant#0\] %s - %s' % (seqno, re.escape('%gMHz' % freq), why))
        deadline = time.monotonic() + 5.0
        while time.monotonic() < deadline:
            await asyncio.sleep(0.2)
            log = read_log()
            if unable.search(log):
                m = reason.search(log)
                if not m:
                    raise AssertionError('diid=%d refused, but not with: %s' % (seqno, why))
                line = log[m.start():log.find('\n', m.start())]
                logger.info('Refused as expected: %s', line)
                await asyncio.sleep(0.5)
                assert seqno not in self.txed, 'diid=%d was refused and sent' % seqno
                return m
        raise AssertionError('diid=%d on %.3f MHz was not refused' % (seqno, freq))

    def expect_settings(self, nodc):
        settings = re.findall(r'Dev/test settings: nocca=\d nodc=(\d)', read_log())
        assert settings and settings[-1] == str(nodc), 'nodc=%s expected, log says %r' % (nodc, settings)

    async def run(self):
        try:
            # Wait until station has synced time with the SX130x, or Class C
            # frames are dropped
            await asyncio.sleep(3.0)
            if mode == 'enforce':
                await self.run_enforce()
            else:
                await self.run_nodc()
            await self.testDone(0)
        except Exception as exc:
            logger.error('%s failed: %s', mode, exc, exc_info=True)
            await self.testDone(1)

    async def run_enforce(self):
        self.expect_settings(0)
        total = 0.0
        for i in range(15):
            await self.expect_sent(867.1, 51, AIR51)
            total += AIR51
        logger.info('Band L: 15 x %.6fs = %.6fs sent, a 16th would make %.6fs of 36s', AIR51, total, total + AIR51)
        await self.expect_refused(867.1, 51,
            r'band L duty cycle: 34s531ms used, 36s allowed in the hour, frees in \S+')

        await self.expect_sent(869.8, 51, AIR51)
        logger.info('Band Q: sent, its budget is separate from band L')

        total = 0.0
        for i in range(2):
            await self.expect_sent(868.9, 20, AIR20)
            total += AIR20
        logger.info('Band N: 2 x %.6fs = %.6fs sent, a 3rd would make %.6fs of 3.6s', AIR20, total, total + AIR20)
        await self.expect_refused(868.9, 20,
            r'band N duty cycle: 2s637ms used, 3s600ms allowed in the hour, frees in \S+')

        await self.expect_refused(868.65, 20, r'no EU868 band for this frequency at 16\.0 dBm')

        # Close the connection from the muxs side. Station reconnects and
        # gets a new router_config, which used to reset the duty cycle.
        await self.ws.close()
        await asyncio.wait_for(self.reconnected.wait(), 20.0)
        logger.info('Station reconnected')
        await asyncio.sleep(3.0)   # time sync again after the radio restart
        self.expect_settings(0)
        # The radio sends after the reconnect (band P is unused)...
        await self.expect_sent(869.525, 20, AIR20)
        # ... and band N is still spent
        await self.expect_refused(868.9, 20,
            r'band N duty cycle: 2s637ms used, 3s600ms allowed in the hour, frees in \S+')

    async def run_nodc(self):
        self.expect_settings(1)
        total = 0.0
        for i in range(4):
            await self.expect_sent(868.9, 20, AIR20)
            total += AIR20
        logger.info('Band N under nodc: 4 x %.6fs = %.6fs sent, past its 3.6s', AIR20, total)
        await self.expect_refused(868.65, 20, r'no EU868 band for this frequency at 16\.0 dBm')


with open("tc.uri","w") as f:
    f.write('ws://localhost:6038')

async def test_start():
    global station, infos, muxs, sim
    infos = tu.Infos()
    muxs = TestMuxs()
    sim = su.LgwSimServer()

    await infos.start_server()
    await muxs.start_server()
    await sim.start_server()

    station_args = ['station','-p', '--temp', '.']
    station = await subprocess.create_subprocess_exec(*station_args)

tstu.setup_logging()

tstu.run_forever(test_start())
