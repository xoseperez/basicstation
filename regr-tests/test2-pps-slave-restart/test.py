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

# A restart of radio slave 0 must give station back its PPS and GPS time.
#
# Radio 0 carries the PPS sync and, through the timesync with the LNS, the
# mapping to GPS time. Its restarted slave starts a new xtime session, so
# both are stale. Station must drop them and acquire them again as at start:
# a new first PPS pulse, a new initial PPS offset, and a new volley of
# timesync messages to the LNS.
#
# The test waits until station has GPS time, kills slave 0 with a signal (a
# fatal exit code would stop the master), and expects all three again, and
# GPS time with them, within 20 s of the master starting the new slave.

import os
import re
import sys
import time
import json
import signal
import asyncio
from asyncio import subprocess

import logging
logger = logging.getLogger('test2-pps-slave-restart')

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

RESTART_WINDOW = 20.0
START_RE = re.compile(r'Master has started slave: pid=(\d+) idx=0 ')


class TestMuxs(tu.Muxs):
    timesyncs = []    # monotonic times of timesync messages from station

    async def handle_timesync(self, ws, msg):
        self.timesyncs.append(time.monotonic())
        await super().handle_timesync(ws, msg)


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


FIRST_PPS = 'First PPS pulse acquired'
INITIAL_OFFSET = 'Obtained initial PPS offset'
PPS_RESET = 'PPS/GPS sync reset after radio restart'
GPS_TIME = 'Timesync with LNS: gpsOffset='


async def scenario():
    try:
        if not await wait_for(lambda: slave_starts, 15):
            return await testDone(1, 'no "Master has started slave" line: not a master/slave run')
        t1, pid1 = slave_starts[0]
        if not await wait_for(lambda: log_count(GPS_TIME), 40):
            return await testDone(1, 'no GPS time before the restart (PPS lines: %d, %d)'
                                  % (log_count(FIRST_PPS), log_count(INITIAL_OFFSET)))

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

        def reacquired():
            return (log_count(FIRST_PPS, t2) >= 1 and log_count(INITIAL_OFFSET, t2) >= 1
                    and any(t >= t2 for t in muxs.timesyncs) and log_count(GPS_TIME, t2) >= 1)
        ok = await wait_for(reacquired, t2 + RESTART_WINDOW - time.monotonic())
        counts = (log_count(PPS_RESET), log_count(FIRST_PPS), log_count(INITIAL_OFFSET),
                  sum(1 for t in muxs.timesyncs if t >= t2), log_count(GPS_TIME, t2))
        summary = ('"%s" x%d, "%s" x%d, "%s" x%d, %d timesync messages and %d GPS time fixes after the restart'
                   % (PPS_RESET, counts[0], FIRST_PPS, counts[1], INITIAL_OFFSET, counts[2], counts[3], counts[4]))
        if not ok or counts[:3] != (1, 2, 2):
            return await testDone(1, summary)
        await testDone(0, 'slave pid=%d replaced by pid=%d: %s' % (pid1, pid2, summary))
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
    sim = su.LgwSimServer()

    await infos.start_server()
    await muxs.start_server()
    await sim.start_server()

    station_args = ['station','-p', '--temp', '.']
    station = await subprocess.create_subprocess_exec(*station_args, stderr=subprocess.PIPE)
    asyncio.ensure_future(read_station_log(station.stderr))
    asyncio.ensure_future(scenario())

tstu.setup_logging()

tstu.run_forever(test_start())
