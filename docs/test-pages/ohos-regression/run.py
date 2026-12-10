#!/usr/bin/env python3
"""Unified CLI for the 8-block OHOS on-device regression suite."""

import argparse
from http.server import ThreadingHTTPServer
import importlib.util
import json
import os
from pathlib import Path
import re
import shutil
import signal
import subprocess
import sys
import urllib.parse

SUITE_DIR = Path(__file__).resolve().parent
REPO_ROOT = SUITE_DIR.parents[2]
MEDIA_DIR = SUITE_DIR / "media"
REPORTS_DIR = SUITE_DIR / "reports"
DEFAULT_HDC = Path(
    "/Applications/DevEco-Studio.app/Contents/sdk/default/openharmony/toolchains/hdc"
)
DEFAULT_PACKAGE = "com.miramira8295.lumiebrowser"

_SERVE_SPEC = importlib.util.spec_from_file_location(
    "chromium_hmos_serve_test_pages", REPO_ROOT / "scripts/serve-test-pages.py"
)
_SERVE_MOD = importlib.util.module_from_spec(_SERVE_SPEC)
_SERVE_SPEC.loader.exec_module(_SERVE_MOD)
RangeRequestHandler = _SERVE_MOD.RangeRequestHandler


# Synthetic fixtures referenced across the 8-block regression HTML probes.
MEDIA_FILES = {
    "test_h264.mp4": [
        "-f", "lavfi", "-i", "color=c=0x00ff00:s=640x360:r=30:d=3",
        "-c:v", "libx264", "-profile:v", "baseline", "-pix_fmt", "yuv420p",
        "-movflags", "+faststart",
    ],
    "test_av.mp4": [
        "-f", "lavfi", "-i", "testsrc2=s=640x360:r=30:d=15",
        "-f", "lavfi", "-i", "sine=f=440:r=48000:d=15",
        "-ac", "2", "-c:v", "libx264", "-profile:v", "high", "-pix_fmt", "yuv420p",
        "-c:a", "aac", "-b:a", "128k", "-movflags", "+faststart",
    ],
    "test_tone.wav": [
        "-f", "lavfi", "-i", "sine=f=440:r=48000:d=8",
        "-ac", "2", "-c:a", "pcm_s16le",
    ],
    "abr_360p.mp4": [
        "-f", "lavfi", "-i", "testsrc2=s=640x360:r=30:d=3",
        "-c:v", "libx264", "-profile:v", "baseline", "-pix_fmt", "yuv420p",
        "-g", "30", "-keyint_min", "30", "-sc_threshold", "0",
        "-movflags", "frag_keyframe+empty_moov+default_base_moof",
    ],
    "abr_720p.mp4": [
        "-f", "lavfi", "-i", "smptebars=s=1280x720:r=30:d=3",
        "-c:v", "libx264", "-profile:v", "baseline", "-pix_fmt", "yuv420p",
        "-g", "30", "-keyint_min", "30", "-sc_threshold", "0",
        "-movflags", "frag_keyframe+empty_moov+default_base_moof",
    ],
    "video_bt601.mp4": [
        "-f", "lavfi", "-i", "smptebars=s=640x360:r=30:d=4",
        "-c:v", "libx264", "-profile:v", "high", "-pix_fmt", "yuv420p",
        "-color_range", "tv", "-colorspace", "smpte170m", "-movflags", "+faststart",
    ],
    "video_h264_bt709.mp4": [
        "-f", "lavfi", "-i", "testsrc2=s=640x360:r=30:d=6",
        "-f", "lavfi", "-i", "sine=f=440:r=48000:d=6",
        "-ac", "2", "-c:v", "libx264", "-profile:v", "main", "-pix_fmt", "yuv420p",
        "-color_range", "tv", "-colorspace", "bt709", "-c:a", "aac", "-b:a", "128k",
        "-movflags", "+faststart",
    ],
    "video_hevc_1080p.mp4": [
        "-f", "lavfi", "-i", "testsrc2=s=1920x1080:r=30:d=6",
        "-f", "lavfi", "-i", "sine=f=523:r=48000:d=6",
        "-ac", "2", "-c:v", "libx265", "-tag:v", "hvc1", "-pix_fmt", "yuv420p",
        "-color_range", "tv", "-c:a", "aac", "-b:a", "128k",
        "-movflags", "+faststart",
    ],
    "video_hevc_hdr10.mp4": [
        "-f", "lavfi", "-i", "smptebars=s=1280x720:r=30:d=4",
        "-c:v", "libx265", "-tag:v", "hvc1", "-profile:v", "main10",
        "-pix_fmt", "yuv420p10le", "-color_range", "tv",
        "-colorspace", "bt2020nc", "-color_trc", "smpte2084", "-color_primaries", "bt2020",
        "-movflags", "+faststart",
    ],
    "video_odd_crop.mp4": [
        "-f", "lavfi", "-i", "testsrc2=s=630x354:r=30:d=4",
        "-c:v", "libx264", "-profile:v", "high", "-pix_fmt", "yuv420p",
        "-movflags", "+faststart",
    ],
    "video_vp9_sw.webm": [
        "-f", "lavfi", "-i", "testsrc2=s=640x360:r=30:d=4",
        "-c:v", "libvpx-vp9", "-pix_fmt", "yuv420p", "-color_range", "tv",
        "-deadline", "realtime", "-cpu-used", "8", "-b:v", "350k",
    ],
    "audio_aac_48k.m4a": [
        "-f", "lavfi", "-i", "sine=f=523:r=48000:d=5",
        "-ac", "2", "-c:a", "aac", "-b:a", "128k",
    ],
    "audio_mp3_44k.mp3": [
        "-f", "lavfi", "-i", "sine=f=659:r=44100:d=5",
        "-ac", "2", "-c:a", "libmp3lame", "-b:a", "128k",
    ],
    "lumie-audit-sample.txt": None,
}


def sanitize_suite_name(raw: str) -> str:
    """Restrict report suite names to safe single-segment filenames."""
    cleaned = re.sub(r"[^a-zA-Z0-9_-]", "_", (raw or "").strip())
    return cleaned.strip("_") or "unknown"


class RegressionHandler(RangeRequestHandler):
    """Serve regression HTML pages, byte-range media fixtures, and JSON reports."""

    extensions_map = {
        **RangeRequestHandler.extensions_map,
        ".html": "text/html; charset=utf-8",
        ".js": "application/javascript; charset=utf-8",
        ".json": "application/json; charset=utf-8",
        ".txt": "text/plain; charset=utf-8",
        ".mp4": "video/mp4",
        ".m4a": "audio/mp4",
        ".webm": "video/webm",
        ".mp3": "audio/mpeg",
        ".wav": "audio/wav",
    }

    def __init__(self, *args, media_dir: Path = MEDIA_DIR,
                 reports_dir: Path = REPORTS_DIR, **kwargs):
        self.media_dir = Path(media_dir)
        self.reports_dir = Path(reports_dir)
        super().__init__(*args, **kwargs)

    def end_headers(self):
        self.send_header("Access-Control-Allow-Origin", "*")
        self.send_header("Cache-Control", "no-store")
        super().end_headers()

    def translate_path(self, path):
        clean_path = urllib.parse.unquote(urllib.parse.urlsplit(path).path)
        rel = clean_path.lstrip("/")
        if rel in MEDIA_FILES:
            return str(self.media_dir / rel)
        if rel.startswith("media/") and rel[6:] in MEDIA_FILES:
            return str(self.media_dir / rel[6:])
        return super().translate_path(path)

    def _send_json(self, status: int, payload: object) -> None:
        body = json.dumps(payload, ensure_ascii=False, indent=2).encode("utf-8")
        self.send_response(status)
        self.send_header("Content-Type", "application/json; charset=utf-8")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def do_OPTIONS(self):
        self.send_response(204)
        self.send_header("Access-Control-Allow-Methods", "GET, POST, OPTIONS")
        self.send_header("Access-Control-Allow-Headers", "Content-Type")
        self.end_headers()

    def do_GET(self):
        parsed = urllib.parse.urlsplit(self.path)
        if parsed.path == "/api/reports":
            self.reports_dir.mkdir(parents=True, exist_ok=True)
            data = {}
            for p in sorted(self.reports_dir.glob("*.json")):
                raw = p.read_text(encoding="utf-8", errors="replace")
                try:
                    data[p.stem] = json.loads(raw)
                except json.JSONDecodeError:
                    data[p.stem] = {"raw": raw}
            self._send_json(200, data)
            return
        super().do_GET()

    def do_POST(self):
        parsed = urllib.parse.urlsplit(self.path)
        if parsed.path == "/report":
            qs = urllib.parse.parse_qs(parsed.query)
            suite = sanitize_suite_name((qs.get("suite") or ["unknown"])[0])
            length = int(self.headers.get("Content-Length", "0"))
            body = self.rfile.read(length) if length > 0 else b"{}"
            self.reports_dir.mkdir(parents=True, exist_ok=True)
            out_path = self.reports_dir / f"{suite}.json"
            out_path.write_bytes(body)
            print(f"REPORT[{suite}] {len(body)} bytes -> {out_path}", flush=True)
            self._send_json(200, {"ok": True, "suite": suite})
            return
        if parsed.path == "/api/reports/reset":
            self.reports_dir.mkdir(parents=True, exist_ok=True)
            removed = 0
            for p in self.reports_dir.glob("*.json"):
                p.unlink()
                removed += 1
            self._send_json(200, {"ok": True, "removed": removed})
            return
        self.send_error(404)


def make_handler(directory: Path = SUITE_DIR, media_dir: Path = MEDIA_DIR,
                 reports_dir: Path = REPORTS_DIR):
    """Build a request handler class bound to custom paths for server/tests."""
    class BoundRegressionHandler(RegressionHandler):
        def __init__(self, *args, **kwargs):
            kwargs.pop("directory", None)
            super().__init__(
                *args,
                directory=str(directory),
                media_dir=media_dir,
                reports_dir=reports_dir,
                **kwargs,
            )
    return BoundRegressionHandler


def find_hdc() -> str:
    env_hdc = os.environ.get("HDC")
    if env_hdc and shutil.which(env_hdc):
        return env_hdc
    which_hdc = shutil.which("hdc")
    if which_hdc:
        return which_hdc
    if DEFAULT_HDC.is_file():
        return str(DEFAULT_HDC)
    raise RuntimeError("Could not find 'hdc' in PATH or DevEco-Studio SDK")


def resolve_device(hdc: str, explicit_serial: str | None) -> str | None:
    if explicit_serial:
        return explicit_serial
    out = subprocess.check_output([hdc, "list", "targets"], text=True).strip()
    targets = [
        line.strip() for line in out.splitlines()
        if line.strip() and "[Empty]" not in line
    ]
    if len(targets) == 1:
        return targets[0]
    return None


def generate_media(media_dir: Path = MEDIA_DIR, force: bool = False) -> None:
    media_dir.mkdir(parents=True, exist_ok=True)
    sample_txt = media_dir / "lumie-audit-sample.txt"
    if force or not sample_txt.is_file() or sample_txt.stat().st_size == 0:
        sample_txt.write_text(
            "Lumie Chromium OHOS Regression Download Sample\n"
            "Verify download pipeline, notification, and Content-Type handling.\n",
            encoding="utf-8",
        )
        print(f"GENERATED {sample_txt.name} ({sample_txt.stat().st_size} B)", flush=True)

    ffmpeg = shutil.which("ffmpeg")
    missing_video = [
        name for name, ff_args in MEDIA_FILES.items()
        if ff_args is not None and (
            force or not (media_dir / name).is_file() or (media_dir / name).stat().st_size == 0
        )
    ]
    if not missing_video:
        print(f"All {len(MEDIA_FILES)} media fixtures already present in {media_dir}.", flush=True)
        return
    if not ffmpeg:
        raise RuntimeError("ffmpeg is required to generate synthetic media fixtures")

    for name in missing_video:
        out_path = media_dir / name
        ff_args = MEDIA_FILES[name]
        cmd = [ffmpeg, "-y", "-hide_banner", "-loglevel", "error", *ff_args, str(out_path)]
        subprocess.run(cmd, check=True)
        print(f"GENERATED {name} ({out_path.stat().st_size} B)", flush=True)


def cmd_serve(args: argparse.Namespace) -> int:
    if not args.skip_media:
        generate_media(MEDIA_DIR, force=False)
    REPORTS_DIR.mkdir(parents=True, exist_ok=True)

    hdc = None
    serial = None
    tunnel_active = False
    if not args.no_rport:
        try:
            hdc = find_hdc()
            serial = resolve_device(hdc, args.device)
        except (RuntimeError, subprocess.CalledProcessError) as exc:
            print(f"Note: hdc auto-rport skipped ({exc})", file=sys.stderr)
            hdc = None

    if hdc and serial:
        spec = f"tcp:{args.port}"
        subprocess.run([hdc, "-t", serial, "rport", spec, spec], check=True)
        tunnel_active = True
        print(f"hdc rport active on {serial}: {spec} -> {spec}", flush=True)
    elif not args.no_rport:
        print("Note: no single target device resolved; running HTTP server without rport.",
              flush=True)

    def _handle_sigterm(_signum, _frame):
        raise KeyboardInterrupt()

    prev_sigterm = signal.signal(signal.SIGTERM, _handle_sigterm)
    ThreadingHTTPServer.allow_reuse_address = True
    handler_cls = make_handler(SUITE_DIR, MEDIA_DIR, REPORTS_DIR)
    try:
        with ThreadingHTTPServer((args.bind, args.port), handler_cls) as server:
            print(f"OHOS_REGRESSION_SERVING http://{args.bind}:{args.port}/", flush=True)
            print(f"On device open: http://localhost:{args.port}/", flush=True)
            try:
                server.serve_forever()
            except KeyboardInterrupt:
                print("\nStopping regression server...", flush=True)
    finally:
        signal.signal(signal.SIGTERM, prev_sigterm)
        if tunnel_active and hdc and serial:
            spec = f"tcp:{args.port}"
            subprocess.run([hdc, "-t", serial, "fport", "rm", spec, spec], check=False)
            print(f"Removed hdc tunnel on {serial}: {spec}", flush=True)
    return 0


def cmd_device_check(args: argparse.Namespace) -> int:
    hdc = find_hdc()
    serial = resolve_device(hdc, args.device)
    if not serial:
        raise RuntimeError("No target device found; pass --device <serial>")

    def shell(cmd: str) -> str:
        return subprocess.check_output([hdc, "-t", serial, "shell", cmd], text=True).strip()

    model = shell("param get const.product.model")
    api = shell("param get const.ohos.apiversion")
    ps_raw = shell(f"ps -ef | grep -E '{args.package}' | grep -v grep || true")
    procs = [line for line in ps_raw.splitlines() if line.strip()]
    main_pid = procs[0].split()[1] if procs and len(procs[0].split()) > 1 else None

    hilog_raw = shell(
        "hilog -x | grep -iE 'AuraShell JIT|OHOS phone Vulkan|OHOS accessibility|"
        "TtsAbility|OHOS download|SIGSEGV|Fatal signal' | tail -n 120 || true"
    )
    jit_lines = [l for l in hilog_raw.splitlines() if "AuraShell JIT" in l]
    vulkan_lines = [l for l in hilog_raw.splitlines() if "OHOS phone Vulkan" in l]
    a11y_lines = [l for l in hilog_raw.splitlines() if "OHOS accessibility" in l]
    tts_lines = [l for l in hilog_raw.splitlines() if "TtsAbility" in l]
    dl_lines = [l for l in hilog_raw.splitlines() if "OHOS download" in l]
    crash_lines = [l for l in hilog_raw.splitlines() if "SIGSEGV" in l or "Fatal signal" in l]

    faultlogs_raw = shell("ls -1 /data/log/faultlog/faultlogger 2>/dev/null || true")
    faultlogs = [l.strip() for l in faultlogs_raw.splitlines() if l.strip()]

    mem_total_line = None
    if main_pid:
        hidump = shell(f"hidumper --mem {main_pid} 2>/dev/null | grep -E 'Total|GL|Graph|ark' || true")
        mem_total_line = hidump.splitlines()

    report = {
        "suite": "runtime_core_device",
        "serial": serial,
        "model": model,
        "apiVersion": api,
        "package": args.package,
        "processCount": len(procs),
        "mainPid": main_pid,
        "processes": procs,
        "faultloggerCount": len(faultlogs),
        "faultlogs": faultlogs[:20],
        "hilogSignals": {
            "jitLines": jit_lines[-5:],
            "vulkanLines": vulkan_lines[-5:],
            "a11yLines": a11y_lines[-5:],
            "ttsLines": tts_lines[-5:],
            "downloadLines": dl_lines[-5:],
            "crashLines": crash_lines[-5:],
        },
        "hidumperMemSummary": mem_total_line,
    }

    REPORTS_DIR.mkdir(parents=True, exist_ok=True)
    out_path = Path(args.out) if args.out else (REPORTS_DIR / "runtime_core_device.json")
    out_path.write_text(json.dumps(report, ensure_ascii=False, indent=2), encoding="utf-8")
    print(json.dumps(report, ensure_ascii=False, indent=2), flush=True)
    print(f"Saved device check -> {out_path}", flush=True)
    return 0


def cmd_host_tests(args: argparse.Namespace) -> int:
    tests = [
        REPO_ROOT / "docs/test-pages/ohos-regression/test_regression_suite.py",
        REPO_ROOT / "scripts/tests/test-serve-test-pages.py",
        REPO_ROOT / "scripts/tests/test-incremental-patches.py",
        REPO_ROOT / "scripts/tests/test-cloud-ci.py",
        REPO_ROOT / "scripts/tests/test-ohos-gpu-state-recovery.py",
        REPO_ROOT / "scripts/tests/test-ohos-audio-routing.py",
        REPO_ROOT / "scripts/tests/test-ohos-floating-window.py",
        REPO_ROOT / "scripts/tests/test-ime-key-events.py",
        REPO_ROOT / "scripts/tests/test-system-font-scale.py",
        REPO_ROOT / "scripts/tests/test-v8-builtins-pgo.py",
        REPO_ROOT / "scripts/tests/test-v8-context-snapshot.py",
        REPO_ROOT / "scripts/tests/test-file-chooser-window-size.py",
    ]
    for script in tests:
        print(f"==> python3 {script.relative_to(REPO_ROOT)}", flush=True)
        subprocess.run([sys.executable, str(script)], cwd=REPO_ROOT, check=True)

    node = shutil.which("node")
    if node:
        node_tests = [
            "scripts/tests/system-picture-in-picture.test.mjs",
            "scripts/tests/web-window-fullscreen.test.mjs",
        ]
        print(f"==> node --test {' '.join(node_tests)}", flush=True)
        subprocess.run([node, "--test", *node_tests], cwd=REPO_ROOT, check=True)

    if args.lumie:
        lumie_dir = Path(args.lumie).resolve()
        test_files = sorted((lumie_dir / "scripts/tests").glob("*.test.mjs"))
        print(f"==> Lumie node --test ({len(test_files)} files)", flush=True)
        subprocess.run(
            [node or "node", "--test", *[str(p) for p in test_files]],
            cwd=lumie_dir,
            check=True,
        )
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest="command", required=True)

    p_gen = sub.add_parser("generate-media", help="Synthesize local test media fixtures")
    p_gen.add_argument("--force", action="store_true", help="Regenerate existing fixtures")

    p_srv = sub.add_parser("serve", help="Run HTTP test server with optional hdc rport")
    p_srv.add_argument("--port", type=int, default=18790)
    p_srv.add_argument("--bind", default="127.0.0.1")
    p_srv.add_argument("--device", default=None)
    p_srv.add_argument("--no-rport", action="store_true")
    p_srv.add_argument("--skip-media", action="store_true")

    p_dev = sub.add_parser("device-check", help="Collect process/JIT/hilog/faultlog telemetry")
    p_dev.add_argument("--device", default=None)
    p_dev.add_argument("--package", default=DEFAULT_PACKAGE)
    p_dev.add_argument("--out", default=None)

    p_host = sub.add_parser("host-tests", help="Run host regression unit tests")
    p_host.add_argument("--lumie", default=None, help="Optional path to Lumie checkout")

    args = parser.parse_args()
    if args.command == "generate-media":
        generate_media(MEDIA_DIR, force=args.force)
        return 0
    if args.command == "serve":
        return cmd_serve(args)
    if args.command == "device-check":
        return cmd_device_check(args)
    if args.command == "host-tests":
        return cmd_host_tests(args)
    return 1


if __name__ == "__main__":
    raise SystemExit(main())
