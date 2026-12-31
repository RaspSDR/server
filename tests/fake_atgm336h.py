#!/usr/bin/env python3
"""A pty stand-in for the ATGM336H-5N71 GNSS module behind /dev/ttyPS1.

tests/test_gps_link_config.js runs tools/gps-link-config.sh against this, because
the change that file implements -- putting the receiver and the PS uart on the
same line speed -- cannot otherwise be exercised without a receiver, and the
bench module has been silent since the 2026-12-31 session (no byte on the uart at
any of six speeds). What is modeled here comes from three sources, all recorded
in TODO.txt:

- the CASIC $PCAS01 <CMD> baud enum (gpsd include/driver_casic.h, citing CASIC
  Multimode Satellite Navigation Receiver Protocol specification V4.2.0.3 s2.3.1)
- the $PCAS03 sentence-mask form and field order (meshtastic/firmware src/gps/
  GPS.cpp sends "$PCAS03,0,0,0,0,0,0,0,0,0,0,,,0,0*02" as "close all NMEA
  sentences, valid for L76K, ATGM336H (and likely other AT6558 devices)", and
  IceNav-v3 lib/gps/gps.cpp sets fields 1,3,4,5 for GGA/GSA/GSV/RMC),
- the line load: the bench measured 10190 bytes in the ~11 s after power-on at
  9600, and jclark/satpulse gpshwtest/HW/atgm332d-5n71.md says the default set
  at 9600 "saturates the line: responses lag by ~6 s or are lost".

Everything the model asserts about itself is a RAM setting: a fresh process
starts at --nvm-baud again, which is the fact that forces gps-link-config.sh to
run at every boot instead of once. The command checksums are enforced, because
the one thing that cannot be checked without hardware is whether this program
computes them correctly -- it is the first thing a wrong checksum would break,
and an earlier note in this repository had $PCAS01,5*04 where the XOR says *19.

Deliberately NOT modeled: the binary CASIC protocol (CFG-PRT, CFG-CFG save), the
constellation select, and the field order of the two trailing mask positions.
gps-link-config.sh sends no binary packet, so nothing here needs one.
"""

import argparse
import os
import pty
import random
import re
import select
import signal
import sys
import termios
import tty
import time

PCAS01_BAUD = {0: 4800, 1: 9600, 2: 19200, 3: 38400, 4: 57600, 5: 115200}

# termios speed constant -> bits per second
SPEED_OF = {}
for name in dir(termios):
    if name.startswith('B'):
        value = getattr(termios, name)
        if isinstance(value, int):
            try:
                SPEED_OF[value] = int(name[1:])
            except ValueError:
                pass

# One 1 Hz cycle of the default sentence set, sized like the real thing. The
# GSV rows are what fill the port: three GPS messages plus the BDS and GLONASS
# equivalents, which is what the bench's 926 B/s was made of.
CYCLE = [
    ('field', 1,  'GPGGA', 66),
    ('field', 2,  'GPGLL', 52),
    ('field', 3,  'GPGSA', 60),
    ('field', 4,  'GPGSV', 315),
    ('field', 5,  'GPRMC', 64),
    ('field', 6,  'GPVTG', 50),
    ('field', 7,  'GPGBS', 45),
    ('field', 8,  'GPGST', 48),
    ('field', 10, 'GPZDA', 42),
    ('field', 13, 'BDGSV', 210),
    ('field', 14, 'GLGSV', 105),
]

# the mask positions the real datasheets do not pin down for this program
EXTRA_FIELDS = {11: 'vendor-extra-11', 12: 'vendor-extra-12'}

MASK_FIELDS = 14


def checksum(body):
    value = 0
    for char in body:
        value ^= ord(char)
    return '%02X' % value


def sentence_for(name, size):
    # A body the length the real sentence is. The budget arithmetic below is
    # only worth anything if the emission has the same size as the accounting;
    # a fixed short body made the model's own 960 B/s cap meaningless, and the
    # measured load came out at half of what this file claims the receiver puts
    # on the port.
    body = '%s,1,2,3,4,5,6,7,8,9,0,1' % name
    while len(body) + 8 < size:
        body += ',2,3,4,5,6,7'
    return '$%s*%s\r\n' % (body, checksum(body))


class Fake:
    def __init__(self, opts):
        self.opts = opts
        self.rate = opts.nvm_baud              # RAM setting, lost on a restart
        self.fields = ['1'] * MASK_FIELDS      # every sentence at 1 Hz
        if opts.no_sentences:
            self.fields = ['0'] * MASK_FIELDS
        self.master, self.slave = pty.openpty()
        # raw and unechoed, like the uart: without it the pty hands the module
        # back its own sentences, which it then reads as commands
        tty.setraw(self.slave)
        self.set_tty_speed(self.rate)
        self.host_rate = None
        self.buf = b''
        self.commands_ok = 0
        self.commands_rejected = 0
        self.emitted = 0
        self.dropped = 0
        self.glitches = 0
        self.second_used = 0
        self.second_start = time.monotonic()
        self.log('boot rate=%d nvm=%d' % (self.rate, opts.nvm_baud))

    def log(self, text):
        sys.stderr.write('fake: %s\n' % text)
        sys.stderr.flush()

    def offered_bytes(self):
        total = 0
        for kind, index, name, size in CYCLE:
            if int(self.fields[index - 1]) > 0:
                total += size
        return total

    def set_tty_speed(self, baud):
        attrs = termios.tcgetattr(self.slave)
        constant = None
        for value, name in SPEED_OF.items():
            if name == baud:
                constant = value
                break
        if constant is None:
            return
        attrs[4] = attrs[5] = constant
        termios.tcsetattr(self.slave, termios.TCSANOW, attrs)

    def observe_host(self):
        try:
            attrs = termios.tcgetattr(self.master)
        except Exception:
            return
        rate = SPEED_OF.get(attrs[5], attrs[5])
        if rate != self.host_rate:
            self.log('host-baud=%s' % rate)
            self.host_rate = rate

    def emit_cycle(self):
        # the port's byte budget is per second, not per cycle: a model that
        # budgeted each cycle would let a 5 Hz configuration put five times the
        # line's capacity on the wire, which is the saturation the real receiver
        # cannot produce
        budget = self.rate // 10
        used = self.second_used
        for _, index, name, size in CYCLE:
            if int(self.fields[index - 1]) == 0:
                continue
            sentence = sentence_for(name, size)
            if used + len(sentence) > budget:
                self.dropped += 1
                continue
            used += len(sentence)
            self.second_used = used
            if self.host_rate is not None and self.host_rate != self.rate:
                # the uart is open at a different speed than the one driving the
                # line: bytes still arrive, they simply do not spell sentences
                sentence = self.glitch(sentence)
                self.glitches += 1
            try:
                os.write(self.master, sentence.encode())
                self.emitted += len(sentence)
            except OSError:
                self.dropped += 1

    def glitch(self, sentence):
        head, _, tail = sentence.partition('*')
        noise = []
        for char in head:
            if char.isalpha() and random.random() < 0.25:
                noise.append(chr((ord(char) + 7) % 123 if ord(char) + 7 < 123 else 'Z'))
            else:
                noise.append(char)
        return '%s*%02X\r\n' % (''.join(noise), random.randint(0, 255))

    def feed(self, chunk):
        self.buf += chunk
        while b'\n' in self.buf:
            line, self.buf = self.buf.split(b'\n', 1)
            line = line.strip(b'\r')
            if not line:
                continue
            self.command(line.decode('latin1'))

    def command(self, line):
        if not line.startswith('$') or '*' not in line:
            self.log('reject %r reason=shape' % line)
            self.commands_rejected += 1
            return
        body, claimed = line[1:].rsplit('*', 1)
        if checksum(body).upper() != claimed.upper():
            # a receiver told to do something with a bad checksum does nothing,
            # which is how a wrong checksum in the tool becomes a visible failure
            self.log('reject %r reason=checksum wanted=%s' % (body, checksum(body)))
            self.commands_rejected += 1
            return
        self.commands_ok += 1
        self.log('cmd=%s' % body)
        match = re.match(r'PCAS01,(\d)$', body)
        if match:
            cmd = int(match.group(1))
            if cmd not in PCAS01_BAUD:
                self.log('refused=PCAS01 reason=no-such-enum')
                return
            if self.opts.refuse_speed:
                self.log('refused=PCAS01 reason=modelled-refusal')
                return
            self.rate = PCAS01_BAUD[cmd]
            self.log('ram-baud=%d volatile=1' % self.rate)
            return
        match = re.match(r'PCAS03,(.*)$', body)
        if match:
            fields = match.group(1).split(',')
            if len(fields) != MASK_FIELDS:
                self.log('refused=PCAS03 reason=%d-fields' % len(fields))
                return
            self.fields = fields
            self.log('mask=%s offered=%dB/s' % (match.group(1), self.offered_bytes()))
            return
        match = re.match(r'PCAS06,(\d)$', body)
        if match:
            if match.group(1) == '0':
                body = 'GPTXT,01,01,02,SW=URANUS5,V5.3.0.0'
                os.write(self.master, ('$%s*%s\r\n' % (body, checksum(body))).encode())
            else:
                # V5 answers the firmware query and not the hardware one
                self.log('no-reply=PCAS06,%s' % match.group(1))
            return
        self.log('ignored=%s' % body)

    def run(self):
        period = 1.0 / self.opts.hz
        next_cycle = time.monotonic()
        stop = []
        signal.signal(signal.SIGTERM, lambda *_: stop.append(True))
        signal.signal(signal.SIGINT, lambda *_: stop.append(True))
        deadline = time.monotonic() + self.opts.max_seconds
        while not stop and time.monotonic() < deadline:
            self.observe_host()
            now = time.monotonic()
            if now - self.second_start >= 1.0:
                self.second_start = now
                self.second_used = 0
            if self.opts.silent:
                time.sleep(0.05)
                continue
            if now >= next_cycle:
                self.emit_cycle()
                next_cycle = now + period
            ready, _, _ = select.select([self.master], [], [], 0.02)
            if ready:
                self.feed(os.read(self.master, 4096))
        self.log('summary commands_ok=%d rejected=%d emitted=%d dropped=%d glitched=%d '
                 'ram_baud=%d nvm_baud=%d' % (self.commands_ok, self.commands_rejected,
                 self.emitted, self.dropped, self.glitches, self.rate, self.opts.nvm_baud))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--port-file', required=True)
    ap.add_argument('--nvm-baud', type=int, default=9600)
    ap.add_argument('--hz', type=int, default=1)
    ap.add_argument('--max-seconds', type=float, default=120)
    ap.add_argument('--silent', action='store_true', help='drive no bytes at all')
    ap.add_argument('--refuse-speed', action='store_true', help='ignore $PCAS01')
    ap.add_argument('--no-sentences', action='store_true', help='all fields off')
    opts = ap.parse_args()

    fake = Fake(opts)
    with open(opts.port_file, 'w') as f:
        f.write(os.ttyname(fake.slave))
        f.flush()
    fake.run()


if __name__ == '__main__':
    main()
