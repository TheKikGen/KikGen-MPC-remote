#!/usr/bin/env python3
"""TCP tap: logs client->server and server->client bytes, then forwards them.

Use it to capture what the original viewer sends when remote control is used:

    python3 tap.py --target 192.168.1.50 --log control.log

The tap listens on 0.0.0.0:7447 (the only port the original uses).  Run it on a
machine the original can reach, then type that machine's address in the original
viewer instead of the MPC's.  Use --listen-port if you prefer another port.  Every
chunk is written as "<dir> <hex>\n" (dir = c2s or s2c) so it can be replayed or
compared with our client.  No modification of the stream is performed.
"""
import argparse
import socket
import threading


def pump(src, dst, log, lock, direction):
    try:
        while True:
            data = src.recv(65536)
            if not data:
                break
            with lock:
                log.write(direction + " " + data.hex() + "\n")
                log.flush()
            dst.sendall(data)
    except OSError:
        pass
    finally:
        for s in (src, dst):
            try:
                s.shutdown(socket.SHUT_RDWR)
            except OSError:
                pass


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--listen-port", type=int, default=7447)
    ap.add_argument("--target", required=True, help="host or host:port of the MPC")
    ap.add_argument("--log", required=True)
    args = ap.parse_args()
    if ":" in args.target:
        host, port = args.target.rsplit(":", 1)
        port = int(port)
    else:
        host, port = args.target, 7447
    srv = socket.socket()
    srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    srv.bind(("0.0.0.0", args.listen_port))
    srv.listen(1)
    print(f"listening on 0.0.0.0:{args.listen_port} -> {host}:{port}", flush=True)
    lock = threading.Lock()
    log = open(args.log, "w", encoding="ascii")
    try:
        while True:
            client, _ = srv.accept()
            upstream = socket.create_connection((host, port))
            print("connection established", flush=True)
            t1 = threading.Thread(target=pump, args=(client, upstream, log, lock, "c2s"), daemon=True)
            t2 = threading.Thread(target=pump, args=(upstream, client, log, lock, "s2c"), daemon=True)
            t1.start()
            t2.start()
            t1.join()
            t2.join()
            client.close()
            upstream.close()
            print("connection closed", flush=True)
    finally:
        log.close()


if __name__ == "__main__":
    main()
