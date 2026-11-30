# --- Revised 3-Clause BSD License ---
# Copyright Semtech Corporation 2022. All rights reserved.
#
# Redistribution and use in source and binary forms, with or without modification,
# are permitted provided that the following conditions are met:
#
#     * Redistributions of source code must retain the above copyright notice,
#       this list of conditions and the following disclaimer.
#     * Redistributions in binary form must reproduce the above copyright notice,
#       this list of conditions and the following disclaimer in the documentation
#       and/or other materials provided with the distribution.
#     * Neither the name of the Semtech corporation nor the names of its
#       contributors may be used to endorse or promote products derived from this
#       software without specific prior written permission.
#
# THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS" AND
# ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED
# WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE
# DISCLAIMED. IN NO EVENT SHALL SEMTECH CORPORATION. BE LIABLE FOR ANY DIRECT,
# INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING,
# BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
# DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF
# LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE
# OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF
# ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.

# A radio slave that restarts must not stop the downlinks on its radio.
#
# The restarted slave starts a new xtime session. Unless timesync starts
# afresh for that radio, station keeps comparing the new session's
# timestamps with the old one's: it logs bogus drifts, never replaces the
# old reference, and drops every class A downlink of the new session as
# "obsolete" until the next router_config.
#
# The test sends an uplink every 1.5 s and the muxs answers each with a
# class A downlink. After 3 downlinks it kills the slave with a signal (a
# fatal exit code would stop the master) and expects the master to start a
# new one, and 3 more downlinks for uplinks received after that, within 20 s.

import os
import re
import sys
import time
import json
import signal
import asyncio
from asyncio import subprocess

import logging
logger = logging.getLogger('test2-slave-restart')

import tcutils as tu
import simutils as su
import testutils as tstu


station = None
infos = None
muxs = None
sim = None

station_log = []     # (monotonic time, line)
slave_starts = []    # (monotonic time, pid) of "Master has started slave ... idx=0"
log_event = None     # set on every station log line

N_DNTXED = 3
RESTART_WINDOW = 20.0
START_RE = re.compile(r'Master has started slave: pid=(\d+) idx=0 ')


class TestLgwSimServer(su.LgwSimServer):
    fcnt = 0

    async def on_connected(self, lgwsim:su.LgwSim) -> None:
        # Each slave process opens its own connection. Send uplinks on this
        # one until the slave behind it goes away.
        asyncio.ensure_future(self.send_updf(lgwsim))

    async def on_tx(self, lgwsim, pkt):
        logger.debug('LGWSIM: TX %r' % (pkt,))

    async def send_updf(self, lgwsim) -> None:
        try:
            while not lgwsim.reader.at_eof():
                fcnt = self.fcnt
                self.fcnt += 1
                logger.debug('LGWSIM - UPDF FCnt=%d' % (fcnt,))
                await lgwsim.send_rx(rps=(7,125), freq=869.525, frame=su.makeDF(fcnt=fcnt, port=1))
                await asyncio.sleep(1.5)
        except (ConnectionError, AttributeError) as exc:
            logger.debug('send_updf: radio connection gone: %r', exc)
        except asyncio.CancelledError:
            pass


class TestMuxs(tu.Muxs):
    updf = []      # (monotonic time, fcnt)
    dntxed = []    # (monotonic time, seqno)

    async def handle_updf(self, ws, msg):
        fcnt = msg['FCnt']
        self.updf.append((time.monotonic(), fcnt))
        logger.debug('UPDF: FCnt=%d xtime=0x%X' % (fcnt, msg['upinfo']['xtime']))
        dnframe = {
            'msgtype' : 'dnmsg',
            'dC'      : 0,
            'dnmode'  : 'updn',
            'priority': 0,
            'RxDelay' : 1,
            'RX1DR'   : msg['DR'],
            'RX1Freq' : msg['Freq'],
            'DevEui'  : '00-00-00-00-11-00-00-01',
            'xtime'   : msg['upinfo']['xtime'],
            'seqno'   : fcnt,
            'MuxTime' : time.time(),
            'rctx'    : msg['upinfo']['rctx'],
            'pdu'     : '0A0B0C0D0E0F',
        }
        await ws.send(json.dumps(dnframe))

    async def handle_dntxed(self, ws, msg):
        logger.debug('DNTXED: seqno=%d' % (msg['seqno'],))
        self.dntxed.append((time.monotonic(), msg['seqno']))


async def testDone(status, msg=''):
    global station
    if station:
        if station.returncode is None:
            station.terminate()
            await station.wait()
        station = None
    if status:
        print(f'TEST FAILED code={status} ({msg})', file=sys.stderr)
    else:
        print(f'TEST PASSED ({msg})', file=sys.stderr)
    os._exit(status)


async def read_station_log(stream):
    # Station logs to stderr: pass it through and keep it for the checks.
    while True:
        line = await stream.readline()
        if not line:
            break
        sys.stderr.buffer.write(line)
        sys.stderr.buffer.flush()
        text = line.decode(errors='replace')
        now = time.monotonic()
        station_log.append((now, text))
        m = START_RE.search(text)
        if m:
            slave_starts.append((now, int(m.group(1))))
        log_event.set()


async def wait_for(cond, timeout):
    # Wait until cond() is true, rechecking on every log line and every 100 ms.
    deadline = time.monotonic() + timeout
    while not cond():
        left = deadline - time.monotonic()
        if left <= 0:
            return False
        log_event.clear()
        try:
            await asyncio.wait_for(log_event.wait(), min(left, 0.1))
        except asyncio.TimeoutError:
            pass
    return True


def log_count(text, since=0.0):
    return sum(1 for t,l in station_log if t >= since and text in l)


def parent_pid(pid):
    try:
        with open('/proc/%d/stat' % pid) as f:
            # The name in parentheses may contain spaces: split after it.
            return int(f.read().rsplit(')', 1)[1].split()[1])
    except (OSError, ValueError, IndexError):
        return None


async def scenario():
    try:
        if not await wait_for(lambda: slave_starts, 15):
            return await testDone(1, 'no "Master has started slave" line: not a master/slave run')
        t1, pid1 = slave_starts[0]
        if not await wait_for(lambda: len(muxs.dntxed) >= N_DNTXED, 30):
            return await testDone(1, 'only %d downlinks before the restart' % len(muxs.dntxed))

        # Kill only the slave the master says it started, and only if it is
        # still station's child: anything else means the test is confused.
        if parent_pid(pid1) != station.pid:
            return await testDone(1, 'pid %d is not a child of station (pid %d)' % (pid1, station.pid))
        logger.info('Killing radio slave pid=%d', pid1)
        os.kill(pid1, signal.SIGKILL)

        if not await wait_for(lambda: len(slave_starts) >= 2, 15):
            return await testDone(1, 'the master did not start a new slave')
        t2, pid2 = slave_starts[1]
        if pid2 == pid1:
            return await testDone(1, 'the new slave has the old pid %d' % pid1)
        logger.info('Slave restarted: pid=%d -> pid=%d', pid1, pid2)

        def after_restart():
            ups = { fcnt for t,fcnt in muxs.updf if t >= t2 }
            return [ seqno for t,seqno in muxs.dntxed if t >= t2 and seqno in ups ]
        if not await wait_for(lambda: len(after_restart()) >= N_DNTXED, t2 + RESTART_WINDOW - time.monotonic()):
            return await testDone(1, '%d downlinks after the restart, expected %d; %d time conversion drops'
                                  % (len(after_restart()), N_DNTXED, log_count('time conversion problems', t2)))

        ups_after = sum(1 for t,_ in muxs.updf if t >= t2)
        restarted = log_count('SX130X#0 radio restarted: timesync starts afresh')
        drifts = log_count('Repeated excessive clock drifts')
        if restarted != 1:
            return await testDone(1, '"radio restarted" logged %d times, expected once' % restarted)
        if drifts:
            return await testDone(1, '%d excessive drift warnings' % drifts)
        await testDone(0, 'slave pid=%d replaced by pid=%d; %d uplinks and %d downlinks after the restart'
                       % (pid1, pid2, ups_after, len(after_restart())))
    except Exception as exc:
        logger.error('scenario failed: %s', exc, exc_info=True)
        await testDone(1, 'exception')


with open("tc.uri","w") as f:
    f.write('ws://localhost:6038')

async def test_start():
    global station, infos, muxs, sim, log_event
    log_event = asyncio.Event()
    infos = tu.Infos()
    muxs = TestMuxs()
    sim = TestLgwSimServer()

    await infos.start_server()
    await muxs.start_server()
    await sim.start_server()

    station_args = ['station','-p', '--temp', '.']
    station = await subprocess.create_subprocess_exec(*station_args, stderr=subprocess.PIPE)
    asyncio.ensure_future(read_station_log(station.stderr))
    asyncio.ensure_future(scenario())

tstu.setup_logging()

tstu.run_forever(test_start())
