#!/usr/bin/env python3
"""Turns a live webcam into small JPEGs the ESP32 clock can draw.

  python keys_stream.py                     Viva The Keys underwater cam
  python keys_stream.py URL                 any YouTube live, .m3u8 or RTSP address
  python keys_stream.py --test              moving test pattern, no internet needed

Needs ffmpeg on the PATH and, for YouTube, yt-dlp plus Deno:
  pip install -U "yt-dlp[default]"          https://deno.com
"""
import argparse, collections, re, shutil, socket, subprocess, sys, threading, time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

CAM = "https://www.youtube.com/watch?v=qi0mY6zVQnY"         # Live Cam in The Lower Keys
CAM_BACKUP = "https://www.youtube.com/@VivaTheKeys/live"    # if it restarts under a new ID

W, H = 480, 320
MAX_JPEG = 40 * 1024          # must match FRAME_MAX in the sketch
STALL_SECONDS = 30
BUFFER_SECONDS = 10           # live video arrives in clumps; hold this much and play it out evenly

cond = threading.Condition()
waiting = collections.deque()  # frames received but not yet shown
latest, seq, latest_at = b"", 0, 0.0


def resolve(url):
    """YouTube page -> direct video address (these expire, so redo it every restart)."""
    if not re.search(r"youtube\.com|youtu\.be", url):
        return url
    r = subprocess.run([sys.executable, "-m", "yt_dlp", "--no-playlist", "-g",
                        "-f", "b[height<=480]/bv*[height<=480]/b", url],
                       capture_output=True, text=True, timeout=120)
    lines = r.stdout.split()
    if not lines:
        raise RuntimeError("yt-dlp failed: " + (r.stderr.strip().splitlines() or ["no output"])[-1])
    return lines[0]


def find_stream(a):
    if a.url:
        return resolve(a.url)
    try:
        return resolve(CAM)
    except Exception as e:
        print(e, "- trying the channel's live page")
        return resolve(CAM_BACKUP)


def ffmpeg_command(src, a):
    # YouTube and JPEG store colour differently (BT.709 and BT.601), so convert or hues shift
    vf = (f"fps={a.fps},scale={W}:{H}:force_original_aspect_ratio=increase"
          f":out_color_matrix=bt601:out_range=pc,crop={W}:{H}")
    if a.test:
        inp = ["-re", "-f", "lavfi", "-i", "testsrc2=size=854x480:rate=30"]
    else:
        # Read as fast as the stream allows; play_evenly() does the timing.
        # Starting a few chunks back fills the buffer straight away.
        inp = (["-live_start_index", "-6"] if ".m3u8" in src else []) + ["-i", src]
    return ["ffmpeg", "-hide_banner", "-loglevel", "error", "-nostdin", *inp, "-an", "-vf", vf,
            "-c:v", "mjpeg", "-pix_fmt", "yuvj420p", "-q:v", str(a.quality), "-f", "mjpeg", "-"]


def capture_once(a):
    src = None if a.test else find_stream(a)
    proc = subprocess.Popen(ffmpeg_command(src, a), stdout=subprocess.PIPE)
    alive = [time.time()]

    def watchdog():
        while proc.poll() is None:
            if time.time() - alive[0] > STALL_SECONDS:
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
                alive[0] = time.time()
                if len(jpg) > MAX_JPEG:
                    print(f"Skipped a {len(jpg) // 1024} KB frame; raise --quality to shrink frames")
                    continue
                while len(waiting) > 3 * BUFFER_SECONDS * a.fps:   # full: make ffmpeg wait
                    time.sleep(0.05)
                    alive[0] = time.time()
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
        filling = time.time()                     # let it part-fill before (re)starting
        while len(waiting) < BUFFER_SECONDS * a.fps * 0.6:
            if waiting and time.time() - filling > 2 * BUFFER_SECONDS:
                break
            time.sleep(0.05)
        due = time.monotonic()
        while waiting:
            with cond:
                latest, seq, latest_at = waiting.popleft(), seq + 1, time.time()
                cond.notify_all()
            level = len(waiting) / (BUFFER_SECONDS * a.fps)          # 1.0 = on target
            due += 1 / (a.fps * min(1.08, max(0.92, 1 + (level - 1) * 0.1)))
            time.sleep(max(0, due - time.monotonic()))
        print("Buffer ran dry, refilling")


def capture_forever(a):
    wait = 2
    while True:
        began = time.time()
        try:
            capture_once(a)
            print("Stream ended")
        except Exception as e:
            print(e)
        wait = 2 if time.time() - began > 60 else min(wait * 2, 120)
        print(f"Reconnecting in {wait}s")
        time.sleep(wait)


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
        if self.path.split("?")[0] != "/frame.jpg":
            return self.reply(404, "text/plain", b"not found")
        # Wait for a frame this connection hasn't had yet. The clock asks when it
        # is ready, so a slow display drops frames instead of falling behind.
        with cond:
            cond.wait_for(lambda: seq != getattr(self, "sent", 0), timeout=3)
            jpg, n, age = latest, seq, time.time() - latest_at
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
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("url", nargs="?", help="webcam address")
    p.add_argument("--test", action="store_true", help="moving test pattern")
    p.add_argument("--fps", type=int, default=20)
    p.add_argument("--quality", type=int, default=7, help="2 = best, 31 = smallest")
    p.add_argument("--port", type=int, default=8090)
    a = p.parse_args()
    if not shutil.which("ffmpeg"):
        sys.exit("ffmpeg not found. Install it and make sure it is on the PATH.")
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
