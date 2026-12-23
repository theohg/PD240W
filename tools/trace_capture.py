#!/usr/bin/env python3
"""Record and read hardware traces of a PD240W_TRACE firmware through a CMSIS-DAP probe.

  trace_capture.py record out.trace -t 20 -c '3:SYST:REBOOT' -c '10:PD:SEL 7'
  trace_capture.py show out.trace [--i2c] [--pins]

record keeps going when the board loses power: it reconnects and starts a new session.
-c sends a console command after that many seconds. The console is also printed live.
File: records as described in src/utils/trace.h, plus two written here:
  'S' new connection, 'C' console text.
"""
import argparse
import os
import re
import select
import shutil
import signal
import socket
import struct
import subprocess
import sys
import time
from pathlib import Path

SYNC = 0xA5
VBUS_MV_PER_COUNT = 3300 / 4096 * 16  # 150k / 10k divider
PINS = {0: "BTN1", 2: "BTN2", 3: "SW_EN", 7: "ENC_A", 8: "ENC_BTN", 9: "PD_IRQ", 12: "SW_READ", 13: "ENC_B"}
CONSOLE_PORT, TRACE_PORT = 19021, 19022
CONTROL_BLOCK = ("0x20000000", "0x42000")


def find_openocd():
    path = os.environ.get("OPENOCD") or shutil.which("openocd")
    if not path:
        found = sorted(Path.home().glob(".pico-sdk/openocd/*/openocd"))
        if not found:
            sys.exit("openocd not found: set OPENOCD")
        path = str(found[-1])
    return path


def start_openocd(openocd, log):
    scripts = Path(openocd).parent / "scripts"
    command = [openocd] + (["-s", str(scripts)] if scripts.is_dir() else [])
    command += ["-f", "interface/cmsis-dap.cfg", "-c", "adapter speed 5000", "-f", "target/rp2040.cfg",
                "-c", "gdb_port disabled; tcl_port disabled; telnet_port disabled", "-c", "init",
                "-c", f'rtt setup {CONTROL_BLOCK[0]} {CONTROL_BLOCK[1]} "SEGGER RTT"', "-c", "rtt polling_interval 5",
                "-c", "rtt start", "-c", f"rtt server start {CONSOLE_PORT} 0", "-c", f"rtt server start {TRACE_PORT} 1"]
    return subprocess.Popen(command, stdout=log, stderr=subprocess.STDOUT, start_new_session=True)


def stop(process):
    if process.poll() is None:
        os.killpg(process.pid, signal.SIGINT)
        try:
            process.wait(2)
        except subprocess.TimeoutExpired:
            os.killpg(process.pid, signal.SIGKILL)
            process.wait()


def connect(process):
    sockets = []
    deadline = time.time() + 3
    while len(sockets) < 2 and time.time() < deadline and process.poll() is None:
        try:
            sockets.append(socket.create_connection(("127.0.0.1", (CONSOLE_PORT, TRACE_PORT)[len(sockets)]), 0.5))
        except OSError:
            time.sleep(0.03)
    return sockets if len(sockets) == 2 else None


def host_record(kind, payload):
    return struct.pack("<BBBI", SYNC, ord(kind), len(payload), int(time.time()) & 0xFFFFFFFF) + payload


def record(args):
    try:
        sessions = record_sessions(args)
    except KeyboardInterrupt:
        sessions = -1  # Stopped by hand: the file is complete up to here
    if not sessions:
        sys.exit("No trace: is this a PD240W_TRACE firmware? See " + args.file + ".openocd")


def record_sessions(args):
    openocd = find_openocd()
    commands = sorted((float(c.split(":", 1)[0]), c.split(":", 1)[1]) for c in args.command)
    log_path = Path(args.file + ".openocd")
    for port in (CONSOLE_PORT, TRACE_PORT):
        with socket.socket() as probe:
            if probe.connect_ex(("127.0.0.1", port)) == 0:
                sys.exit(f"Port {port} is already in use: is another recording running?")
    begin = time.time()
    trace_bytes = sessions = 0
    with open(args.file, "wb") as out:
        while time.time() - begin < args.time:
            log_path.write_text("")
            with open(log_path, "w") as log:
                process = start_openocd(openocd, log)
            sockets = None
            try:
                sockets = connect(process)
                if not sockets:
                    time.sleep(0.1)
                    continue
                console, trace = sockets
                sessions += 1
                out.write(host_record("S", str(round(time.time() - begin, 3)).encode()))
                # Trace records can be cut anywhere: only insert host records between whole ones.
                pending = b""
                alive = True
                while alive and time.time() - begin < args.time:
                    while commands and time.time() - begin >= commands[0][0]:
                        console.sendall(commands.pop(0)[1].encode() + b"\r\n")
                    for ready in select.select(sockets, [], [], 0.05)[0]:
                        data = ready.recv(65536)
                        if not data:
                            alive = False
                        elif ready is console:
                            sys.stdout.write(data.decode(errors="replace"))
                            sys.stdout.flush()
                            for i in range(0, len(data), 200):
                                out.write(host_record("C", data[i:i + 200]))
                        else:
                            trace_bytes += len(data)
                            pending += data
                            whole = whole_records(pending)
                            out.write(pending[:whole])
                            pending = pending[whole:]
                    if process.poll() is not None or re.search(r"Failed to read|DAP|failed|lost", log_path.read_text()[-2000:]
                                                               .split("Listening on port")[-1]):
                        alive = False
            except OSError:
                pass  # Connection lost: start again
            finally:
                for s in sockets or []:
                    s.close()
                stop(process)
    print(f"\n{args.file}: {sessions} connection(s), {trace_bytes} trace bytes", file=sys.stderr)
    return sessions


def whole_records(data):
    position = 0
    while position + 7 <= len(data):
        if data[position] != SYNC:
            position += 1
            continue
        end = position + 7 + data[position + 2]
        if end > len(data):
            break
        position = end
    return position


def records(data):
    """Yield (type, time in microseconds, payload)."""
    position = 0
    while position + 7 <= len(data):
        if data[position] != SYNC or chr(data[position + 1]) not in "IVPDSC":
            position += 1
            continue
        _, kind, length, stamp = struct.unpack_from("<BBBI", data, position)
        yield chr(kind), stamp, data[position + 7:position + 7 + length]
        position += 7 + length


def show(args):
    last_vbus = None
    console = ""
    for kind, stamp, payload in records(Path(args.file).read_bytes()):
        prefix = f"{stamp / 1e6:11.6f} "
        if kind == "S":
            print(f"--- connected at {payload.decode()} s")
            last_vbus = None
        elif kind == "C":
            console += payload.decode(errors="replace")
            *lines, console = console.split("\n")
            for line in lines:
                print(" " * 12 + "| " + line.rstrip())
        elif kind == "V":
            mv = struct.unpack("<H", payload)[0] * VBUS_MV_PER_COUNT
            if last_vbus is None or abs(mv - last_vbus) > max(100, last_vbus * 0.01):
                print(f"{prefix}VBUS {mv / 1000:.2f} V")
                last_vbus = mv
        elif kind == "D":
            print(f"{prefix}{struct.unpack('<H', payload)[0]} records lost")
        elif kind == "P" and args.pins:
            levels = struct.unpack("<I", payload)[0]
            print(prefix + " ".join(f"{name}={levels >> pin & 1}" for pin, name in PINS.items()))
        elif kind == "I" and args.i2c:
            address, flags, result, duration, skipped, reg, length = struct.unpack_from("<BBhHBBH", payload)
            text = payload[10:].hex(" ") + (" ..." if length > len(payload) - 10 else "")
            print(f"{prefix}{'R' if flags & 1 else 'W'} {address:02x}.{reg:02x} [{length}] {text} "
                  f"({duration} us{', FAILED ' + str(result) if result != length else ''}"
                  f"{f', {skipped} skipped before' if skipped else ''})")


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(required=True)
    p = commands.add_parser("record")
    p.add_argument("file")
    p.add_argument("-t", "--time", type=float, default=30, help="seconds")
    p.add_argument("-c", "--command", action="append", default=[], metavar="SECONDS:COMMAND")
    p.set_defaults(run=record)
    p = commands.add_parser("show")
    p.add_argument("file")
    p.add_argument("--i2c", action="store_true")
    p.add_argument("--pins", action="store_true")
    p.set_defaults(run=show)
    args = parser.parse_args()
    args.run(args)


if __name__ == "__main__":
    main()
