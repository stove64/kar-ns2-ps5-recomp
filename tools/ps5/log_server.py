#!/usr/bin/env python3
"""Receive the kar-ps5 probe's log on your PC.

    python tools/ps5/log_server.py [--port 9944] [--out logs]

Listens for the console, prints each line as it arrives and keeps every run in
logs/probe-<time>.txt. Stop it with Ctrl+C. Needs only Python 3, on Windows, macOS or
Linux; allow it through the firewall on your local network when Windows asks.
"""
import argparse
import datetime
import pathlib
import socket

# Windows does not interrupt a blocking socket call for Ctrl+C, so every wait below is
# short and repeated: Ctrl+C then takes effect within half a second.
TICK = 0.5


def receive(connection, address, out):
    stamp = datetime.datetime.now().strftime("%Y%m%d-%H%M%S")
    path = out / f"probe-{stamp}.txt"
    print(f"\n--- {address} connected, saving to {path}")
    connection.settimeout(TICK)
    passed = failed = 0
    pending = b""
    with path.open("w", encoding="utf-8") as log:
        while True:
            try:
                data = connection.recv(65536)
            except socket.timeout:
                continue
            except OSError:
                break
            if not data:
                break
            pending += data
            *lines, pending = pending.split(b"\n")
            for raw in lines:
                line = raw.decode("utf-8", "replace").rstrip("\r")
                print(line)
                log.write(line + "\n")
                passed += " PASS " in line
                failed += " FAIL " in line
            log.flush()
    print(f"--- {address} closed: {passed} passed, {failed} failed")


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--port", type=int, default=9944)
    parser.add_argument("--out", default="logs")
    args = parser.parse_args()
    out = pathlib.Path(args.out)
    out.mkdir(parents=True, exist_ok=True)

    server = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    server.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    server.bind(("0.0.0.0", args.port))
    server.listen(1)
    server.settimeout(TICK)
    print(f"waiting for the console on port {args.port} (Ctrl+C stops)")
    try:
        while True:
            try:
                connection, (address, _) = server.accept()
            except socket.timeout:
                continue
            with connection:
                receive(connection, address, out)
    except KeyboardInterrupt:
        print("\nstopped")
    finally:
        server.close()


if __name__ == "__main__":
    main()
