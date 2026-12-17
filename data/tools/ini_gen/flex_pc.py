#!/usr/bin/env python3
"""flex_vision PC-side test tool.

Two subcommands:

  probe   Show the SDP-declared format of one RTSP stream and measure its real
          frame rate over a few seconds (SDP's avg_frame_rate is a declaration,
          not the actual encode rate).

  relay   Re-serve one or more RTSP streams as MPEG-TS over TCP. This works
          around the lab VPN dropping UDP: RTSP/RTP over UDP cannot be pulled
          directly, but a plain TCP MPEG-TS connection gets through. Each client
          connection spawns its own ffmpeg (a single ffmpeg -listen 1 blocks when
          no client is attached and back-pressures the board encoder).

The board IP changes after every power cycle, so both subcommands take explicit
URLs (or --board/--streams to build the standard rtsp://IP:8554/axstreamN list).

Examples:
    flex_pc.py probe  --board x.x.x.x --streams 3
    flex_pc.py relay  --board x.x.x.x --streams 3 --base-port 9000
    flex_pc.py relay  --url rtsp://x.x.x.x:8554/axstream0 --port 9000 \\
                      --url rtsp://x.x.x.x:8554/axstream2 --port 9002
    # pull a relayed stream:
    ffplay -i tcp://127.0.0.1:9000
"""

import argparse
import subprocess
import sys
import threading
import socket

RTSP_PORT = 8554


def _rtsp_url(board, idx):
    return f"rtsp://{board}:{RTSP_PORT}/axstream{idx}"


def _add_board_streams(p, args):
    """Expand --board/--streams into args.urls/args.ports pairs."""
    urls = list(args.urls)
    ports = list(args.ports)
    if args.board:
        n = args.streams
        for i in range(n):
            urls.append(_rtsp_url(args.board, i))
        if args.relay:
            ports.extend(range(args.base_port, args.base_port + n))
    return urls, ports


# --------------------------------------------------------------------------- probe
def run_probe(url, duration):
    info = {}
    try:
        out = subprocess.run(
            ["ffprobe", "-v", "error", "-rtsp_transport", "tcp",
             "-select_streams", "v:0",
             "-show_entries", "stream=codec_name,width,height,avg_frame_rate",
             "-of", "default=noprint_wrappers=1", url],
            capture_output=True, text=True, timeout=20,
        )
        for line in out.stdout.splitlines():
            if "=" in line:
                k, v = line.split("=", 1)
                info[k.strip()] = v.strip()
    except (subprocess.TimeoutExpired, OSError) as e:
        print(f"probe: ffprobe failed: {e}", file=sys.stderr)

    frames = 0
    try:
        proc = subprocess.Popen(
            ["ffmpeg", "-hide_banner", "-nostats", "-rtsp_transport", "tcp",
             "-i", url, "-an", "-t", str(duration), "-f", "null", "-",
             "-progress", "pipe:1"],
            stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True,
        )
        for line in proc.stdout:
            line = line.strip()
            if line.startswith("frame="):
                try:
                    frames = max(frames, int(line.split("=", 1)[1]))
                except ValueError:
                    pass
        proc.wait()
    except OSError as e:
        print(f"probe: ffmpeg failed: {e}", file=sys.stderr)

    real_fps = frames / duration if duration else 0.0
    print(f"{url}")
    print(f"  codec        = {info.get('codec_name', '?')}")
    print(f"  resolution   = {info.get('width', '?')}x{info.get('height', '?')}")
    print(f"  avg_frame_rate(SDP) = {info.get('avg_frame_rate', '?')}")
    print(f"  measured fps = {real_fps:.2f} ({frames} frames / {duration}s)")


# --------------------------------------------------------------------------- relay
def _ffmpeg_cmd(url):
    return [
        "ffmpeg", "-nostdin", "-loglevel", "quiet",
        "-rtsp_transport", "tcp", "-i", url,
        "-map", "0:v:0", "-c:v", "copy", "-an",
        "-f", "mpegts", "-muxdelay", "0.1", "-muxpreload", "0.1", "-",
    ]


def _serve(client, url):
    try:
        proc = subprocess.Popen(
            _ffmpeg_cmd(url), stdin=subprocess.DEVNULL,
            stdout=client, stderr=subprocess.DEVNULL,
        )
        proc.wait()
    finally:
        try:
            client.close()
        except OSError:
            pass


def _listen(port, url):
    srv = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    srv.bind(("0.0.0.0", port))
    srv.listen(5)
    print(f"relay: tcp://0.0.0.0:{port} -> {url}")
    while True:
        conn, _ = srv.accept()
        threading.Thread(target=_serve, args=(conn, url), daemon=True).start()


def run_relay(urls, ports):
    if len(urls) != len(ports):
        print("relay: need one --port per --url/stream", file=sys.stderr)
        return 1
    threads = [
        threading.Thread(target=_listen, args=(port, url), daemon=True)
        for port, url in zip(ports, urls)
    ]
    for t in threads:
        t.start()
    try:
        for t in threads:
            t.join()
    except KeyboardInterrupt:
        pass
    return 0


def main(argv=None):
    p = argparse.ArgumentParser(prog="flex_pc.py", description=__doc__.splitlines()[0])
    sub = p.add_subparsers(dest="cmd", required=True)

    sp = sub.add_parser("probe", help="probe stream info + real fps")
    sp.add_argument("--url", action="append", default=[])
    sp.add_argument("--board", help="board IP (builds rtsp://IP:8554/axstreamN)")
    sp.add_argument("--streams", type=int, default=1, help="stream count for --board")
    sp.add_argument("--duration", type=float, default=8.0, help="fps measure window (s)")
    sp.set_defaults(relay=False)

    sr = sub.add_parser("relay", help="re-serve RTSP as MPEG-TS over TCP")
    sr.add_argument("--url", action="append", default=[])
    sr.add_argument("--port", action="append", type=int, default=[])
    sr.add_argument("--board", help="board IP (builds rtsp://IP:8554/axstreamN)")
    sr.add_argument("--streams", type=int, default=1, help="stream count for --board")
    sr.add_argument("--base-port", type=int, default=9000,
                    help="first local listen port for --board/--streams")
    sr.set_defaults(relay=True)

    args = p.parse_args(argv)

    if args.cmd == "probe":
        urls, _ = _add_board_streams(p, args)
        if not urls:
            p.error("probe: give --url or --board")
        for u in urls:
            run_probe(u, args.duration)
        return 0

    urls, ports = _add_board_streams(p, args)
    if not urls:
        p.error("relay: give --url/--port or --board")
    return run_relay(urls, ports)


if __name__ == "__main__":
    sys.exit(main())
