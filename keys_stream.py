#!/usr/bin/env python3
"""Turns a live webcam into small JPEGs the ESP32 clock can draw.

  python keys_stream.py                     the cams listed in cams.txt
  python keys_stream.py URL                 the same, with this one added at the front
  python keys_stream.py --test              moving test pattern, no internet needed

Needs ffmpeg on the PATH and, for YouTube, yt-dlp plus Deno:
  pip install -U "yt-dlp[default]"          https://deno.com
"""
import argparse, collections, os, re, shutil, socket, subprocess, sys, threading, time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

CAM_FILE = os.path.join(os.path.dirname(os.path.abspath(__file__)), "cams.txt")
MAX_CAMS = 6                  # must match the sketch
LINK_LIFE = 3600              # YouTube's direct links last a few hours; reuse them for one

W, H = 480, 320
MAX_JPEG = 40 * 1024          # must match FRAME_MAX in the sketch
STALL_SECONDS = 30
BUFFER_SECONDS = 10           # live video arrives in clumps; hold this much and play it out evenly

cond = threading.Condition()   # guards everything below
waiting = collections.deque()  # frames received but not yet shown
latest, seq, latest_at = b"", 0, 0.0
cams = []                      # (name, [link, backup link])
current = 0                    # which cam is playing
switches = 0                   # goes up every time the cam changes
child = None                   # the yt-dlp or ffmpeg now running
links = {}                     # link -> (direct address, when we got it)


class Switched(Exception):
    """The clock picked another cam, so drop what we were doing."""


def load_cams(extra=None):
    found = [("Custom cam", [extra])] if extra else []
    try:
        with open(CAM_FILE, encoding="utf-8") as f:
            for line in f:
                parts = [p.strip() for p in line.split("|")]
                if line.strip() and not line.startswith("#") and len(parts) > 1 and parts[1]:
                    if parts[1] != extra:
                        found.append((parts[0][:23], [p for p in parts[1:] if p]))
                    else:
                        found[0] = (parts[0][:23], found[0][1])
    except OSError as e:
        print("Could not read cams.txt:", e)
    return found[:MAX_CAMS]


def select(n):
    global current, switches, latest
    with cond:
        if n == current or not 0 <= n < len(cams):
            return
        current, switches, latest = n, switches + 1, b""
        waiting.clear()
        if child and child.poll() is None:
            child.kill()
        cond.notify_all()
    print("Switching to", cams[n][0])


def launch(command, mine, **options):
    """Runs a program that select() can stop."""
    global child
    with cond:
        if switches != mine:
            raise Switched
        child = subprocess.Popen(command, stdout=subprocess.PIPE, **options)
        return child


def resolve(url, mine):
    """YouTube page -> (direct video address, is it bigger than we need?)"""
    if not re.search(r"youtube\.com|youtu\.be", url):
        return url, False
    address, when, big = links.get(url, ("", 0, False))
    if address and time.monotonic() - when < LINK_LIFE:
        return address, big
    p = launch([sys.executable, "-m", "yt_dlp", "--no-playlist",
                # closest to 480p: the biggest up to that, or else the smallest above it
                "-f", "bv*", "-S", "res:480,fps:30,vcodec:h264",
                "--print", "%(height)s@%(fps)s %(vcodec)s", "--print", "urls", url], mine, stderr=subprocess.PIPE, text=True)
    try:
        out, err = p.communicate(timeout=120)
    except subprocess.TimeoutExpired:
        p.kill()
        p.communicate()
        raise RuntimeError("yt-dlp took too long")
    if switches != mine:
        raise Switched
    if not out.split():
        raise RuntimeError("yt-dlp failed: " + (err.strip().splitlines() or ["no output"])[-1])
    picked, address = out.splitlines()[0], out.split()[-1]
    print("Stream size:", picked)
    size = re.match(r"(\d+)@(\d+)", picked)
    big = not size or int(size[1]) * int(size[2]) > 480 * 30
    links[url] = (address, time.monotonic(), big)
    return address, big


def find_stream(cam, mine):
    for i, url in enumerate(cam[1]):
        try:
            return resolve(url, mine)
        except RuntimeError as e:
            if i == len(cam[1]) - 1:
                raise
            print(e, "- trying the backup link")


def ffmpeg_command(src, a, big=False):
    # YouTube and JPEG store colour differently (BT.709 and BT.601), so convert or hues shift
    # (colormatrix on the small picture is far cheaper than asking scale to do it)
    vf = (f"fps={a.fps},scale={W}:{H}:force_original_aspect_ratio=increase,crop={W}:{H}"
          ",colormatrix=bt709:bt601")
    if a.test:
        inp = ["-re", "-f", "lavfi", "-i", "testsrc2=size=854x480:rate=30"]
    else:
        # Read as fast as the stream allows; play_evenly() does the timing.
        # Starting a few chunks back fills the buffer straight away.
        inp = (["-live_start_index", "-6"] if ".m3u8" in src else []) + ["-i", src]
        if big:      # skip detail that disappears when shrunk to 480 wide, to spare the processor
            inp = ["-skip_loop_filter", "all", "-skip_frame", "noref"] + inp
    return ["ffmpeg", "-hide_banner", "-loglevel", "error", "-nostdin", *inp, "-an", "-vf", vf,
            "-c:v", "mjpeg", "-pix_fmt", "yuvj420p", "-q:v", str(a.quality), "-f", "mjpeg", "-"]


def capture_once(a, cam, mine):
    src, big = (None, False) if a.test else find_stream(cam, mine)
    proc = launch(ffmpeg_command(src, a, big), mine)
    alive = [time.monotonic()]

    def watchdog():
        while proc.poll() is None:
            if time.monotonic() - alive[0] > STALL_SECONDS:
                print("Stream stalled")
                proc.kill()
                return
            time.sleep(1)
    threading.Thread(target=watchdog, daemon=True).start()

    buf, started = b"", False
    try:
        while chunk := proc.stdout.read1(65536):
            buf += chunk
            while (end := buf.find(b"\xff\xd9")) >= 0:      # end-of-JPEG marker
                start = buf.find(b"\xff\xd8")
                jpg, buf = buf[start:end + 2], buf[end + 2:]
                if start < 0 or start > end:
                    continue
                alive[0] = time.monotonic()
                if len(jpg) > MAX_JPEG:
                    print(f"Skipped a {len(jpg) // 1024} KB frame; raise --quality to shrink frames")
                    continue
                while len(waiting) > 3 * BUFFER_SECONDS * a.fps and switches == mine:   # full: make ffmpeg wait
                    time.sleep(0.05)
                    alive[0] = time.monotonic()
                with cond:
                    if switches != mine:
                        raise Switched
                    waiting.append(jpg)
                if not started:
                    started = True
                    print(f"Video running, {len(jpg) / 1024:.0f} KB per frame")
    finally:
        proc.kill()
        proc.wait()


def play_evenly(a):
    """Shows buffered frames at a steady rate, nudging the speed to keep the buffer level."""
    global latest, seq, latest_at
    while True:
        filling = time.monotonic()                     # let it part-fill before (re)starting
        while len(waiting) < BUFFER_SECONDS * a.fps * 0.6:
            if not waiting:
                filling = time.monotonic()
            elif time.monotonic() - filling > BUFFER_SECONDS:
                break
            time.sleep(0.05)
        due = time.monotonic()
        while True:
            with cond:
                if not waiting:
                    break
                latest, seq, latest_at = waiting.popleft(), seq + 1, time.monotonic()
                cond.notify_all()
            level = len(waiting) / (BUFFER_SECONDS * a.fps)          # 1.0 = on target
            due += 1 / (a.fps * min(1.08, max(0.92, 1 + (level - 1) * 0.1)))
            time.sleep(max(0, due - time.monotonic()))
        if latest:
            print("Buffer ran dry, refilling")


def capture_forever(a):
    wait = 2
    while True:
        with cond:
            mine, cam = switches, cams[current]
        began = time.monotonic()
        try:
            capture_once(a, cam, mine)
            print("Stream ended")
        except Switched:
            pass
        except Exception as e:
            print(e)
        if switches != mine:
            wait = 2
            continue
        if time.monotonic() - began < 60:
            for url in cam[1]:                    # the saved link may have gone stale
                links.pop(url, None)
        wait = 2 if time.monotonic() - began > 60 else min(wait * 2, 120)
        print(f"Reconnecting in {wait}s")
        with cond:
            cond.wait_for(lambda: switches != mine, timeout=wait)


class Handler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"        # keep the connection open between frames
    disable_nagle_algorithm = True
    wbufsize = -1                        # send headers and image together
    timeout = 60

    def do_GET(self):
        if self.path == "/":
            body = (b"<body style='margin:0;background:#111'><img id=i width=960><script>"
                    b"i.onload=()=>i.src='/frame.jpg?'+Date.now();i.onerror=()=>setTimeout(i.onload,1000);"
                    b"i.onload()</script>")
            return self.reply(200, "text/html", body)
        path, _, query = self.path.partition("?")
        if path == "/cams":
            names = "\n".join(name for name, _ in cams)
            return self.reply(200, "text/plain; charset=utf-8", names.encode())
        if path != "/frame.jpg":
            return self.reply(404, "text/plain", b"not found")
        wanted = re.match(r"cam=(\d+)$", query)
        if wanted:
            select(int(wanted.group(1)))
        # Wait for a frame this connection hasn't had yet. The clock asks when it
        # is ready, so a slow display drops frames instead of falling behind.
        with cond:
            cond.wait_for(lambda: latest and seq != getattr(self, "sent", 0), timeout=3)
            jpg, n, age = latest, seq, time.monotonic() - latest_at
        if not jpg or age > 10:
            return self.reply(503, "text/plain", b"no video")
        self.sent = n
        self.reply(200, "image/jpeg", jpg)

    def reply(self, code, kind, body):
        self.send_response(code)
        self.send_header("Content-Type", kind)
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        self.wfile.write(body)

    def log_message(self, *args):
        pass


def my_ip():
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    try:
        s.connect(("192.0.2.1", 9))      # sends nothing, just picks the interface
        return s.getsockname()[0]
    except OSError:
        return "THIS-COMPUTER"
    finally:
        s.close()


def main():
    global cams
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("url", nargs="?", help="an extra cam to put first")
    p.add_argument("--test", action="store_true", help="moving test pattern")
    p.add_argument("--fps", type=int, default=20)
    p.add_argument("--quality", type=int, default=7, help="2 = best, 31 = smallest")
    p.add_argument("--port", type=int, default=8090)
    a = p.parse_args()
    if not shutil.which("ffmpeg"):
        sys.exit("ffmpeg not found. Install it and make sure it is on the PATH.")
    cams = load_cams(a.url) or [("Test", [])]
    print("Cams:", ", ".join(name for name, _ in cams))
    print(f'FRAME_URL for config.h:  "http://{my_ip()}:{a.port}/frame.jpg"')
    print(f"Preview in a browser:    http://localhost:{a.port}/")
    threading.Thread(target=capture_forever, args=(a,), daemon=True).start()
    threading.Thread(target=play_evenly, args=(a,), daemon=True).start()
    try:
        ThreadingHTTPServer(("", a.port), Handler).serve_forever()
    except KeyboardInterrupt:
        pass


if __name__ == "__main__":
    main()
