#!/usr/bin/env python3
"""Unit tests for the 8-block OHOS on-device regression suite."""

import http.client
from http.server import ThreadingHTTPServer
import importlib.util
import json
from pathlib import Path
import re
import tempfile
import threading
import unittest

SUITE_DIR = Path(__file__).resolve().parent
_SPEC = importlib.util.spec_from_file_location("ohos_regression_run", SUITE_DIR / "run.py")
_RUN_MOD = importlib.util.module_from_spec(_SPEC)
_SPEC.loader.exec_module(_RUN_MOD)

EXPECTED_PROBES = [
    "angle_webgl_regression.html",
    "angle_zero_copy.html",
    "skia_dmsaa_hdr.html",
    "dawn_probe.html",
    "dawn_probe_extra.html",
    "media_suite1_video_zc_codec.html",
    "media_suite2_audio_smc.html",
    "media_suite3_camera_capture_orientation.html",
    "media_suite4_graphite_video.html",
    "media_webcodecs_probe.html",
    "display_compositing_probe.html",
    "runtime_core_probe.html",
    "device_hardware_probe.html",
    "interaction_system_probe.html",
]


class SuiteAssetsTest(unittest.TestCase):
    def test_expected_files_and_hub_links_exist(self):
        self.assertTrue((SUITE_DIR / "index.html").is_file())
        self.assertTrue((SUITE_DIR / "native/ohos_gfx_probe.c").is_file())
        hub_html = (SUITE_DIR / "index.html").read_text(encoding="utf-8")
        for page in EXPECTED_PROBES:
            path = SUITE_DIR / page
            self.assertTrue(path.is_file(), f"Missing probe page: {page}")
            self.assertIn(f'href="/{page}"', hub_html, f"Hub missing link to {page}")

    def test_media_references_match_manifest(self):
        media_ext_re = re.compile(
            r"""['"]/?([A-Za-z0-9_.-]+\.(?:mp4|m4a|mp3|wav|webm|txt))(?:\?[^'"]*)?['"]"""
        )
        referenced = set()
        for page in EXPECTED_PROBES:
            txt = (SUITE_DIR / page).read_text(encoding="utf-8")
            for name in media_ext_re.findall(txt):
                referenced.add(name)
                self.assertIn(
                    name,
                    _RUN_MOD.MEDIA_FILES,
                    f"{page} references {name} which is missing from MEDIA_FILES",
                )
        self.assertGreaterEqual(len(referenced), 13)


class RegressionServerTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory()
        root = Path(cls.tmp.name)
        cls.media_dir = root / "media"
        cls.reports_dir = root / "reports"
        cls.media_dir.mkdir()
        cls.reports_dir.mkdir()
        (cls.media_dir / "test_h264.mp4").write_bytes(b"0123456789ABCDEF" * 64)
        (cls.media_dir / "lumie-audit-sample.txt").write_text("sample-download\n", encoding="utf-8")

        class QuietBound(_RUN_MOD.make_handler(SUITE_DIR, cls.media_dir, cls.reports_dir)):
            def log_message(self, *_args):
                pass

        cls.server = ThreadingHTTPServer(("127.0.0.1", 0), QuietBound)
        cls.thread = threading.Thread(target=cls.server.serve_forever, daemon=True)
        cls.thread.start()

    @classmethod
    def tearDownClass(cls):
        cls.server.shutdown()
        cls.server.server_close()
        cls.thread.join()
        cls.tmp.cleanup()

    def request(self, method: str, path: str, headers=None, body=None):
        conn = http.client.HTTPConnection(*self.server.server_address, timeout=5)
        try:
            conn.request(method, path, body=body, headers=headers or {})
            resp = conn.getresponse()
            return resp.status, dict(resp.getheaders()), resp.read()
        finally:
            conn.close()

    def test_hub_and_media_serving_with_ranges(self):
        status, headers, body = self.request("GET", "/")
        self.assertEqual(status, 200)
        self.assertIn(b"Chromium OHOS", body)
        self.assertEqual(headers.get("Access-Control-Allow-Origin"), "*")

        status, headers, body = self.request("GET", "/test_h264.mp4?v=2")
        self.assertEqual(status, 200)
        self.assertEqual(len(body), 1024)

        status, headers, body = self.request(
            "GET", "/test_h264.mp4?v=2", headers={"Range": "bytes=0-15"}
        )
        self.assertEqual(status, 206)
        self.assertEqual(headers.get("Content-Range"), "bytes 0-15/1024")
        self.assertEqual(body, b"0123456789ABCDEF")

        status, _, body = self.request("GET", "/lumie-audit-sample.txt")
        self.assertEqual(status, 200)
        self.assertEqual(body, b"sample-download\n")

    def test_report_lifecycle_and_sanitization(self):
        payload = json.dumps({"ok": True, "score": 100}).encode("utf-8")
        status, _, resp_body = self.request(
            "POST",
            "/report?suite=test_suite",
            headers={"Content-Type": "application/json", "Content-Length": str(len(payload))},
            body=payload,
        )
        self.assertEqual(status, 200)
        self.assertEqual(json.loads(resp_body)["suite"], "test_suite")
        self.assertTrue((self.reports_dir / "test_suite.json").is_file())

        # Path traversal characters must be neutralized inside reports_dir.
        status, _, resp_body = self.request(
            "POST",
            "/report?suite=../../escape",
            headers={"Content-Type": "application/json", "Content-Length": str(len(payload))},
            body=payload,
        )
        self.assertEqual(status, 200)
        self.assertEqual(list(Path(self.tmp.name).glob("escape*")), [])
        self.assertTrue((self.reports_dir / "escape.json").is_file())

        status, _, list_body = self.request("GET", "/api/reports")
        self.assertEqual(status, 200)
        listed = json.loads(list_body)
        self.assertIn("test_suite", listed)
        self.assertTrue(listed["test_suite"]["ok"])

        status, _, _ = self.request("POST", "/api/reports/reset")
        self.assertEqual(status, 200)
        self.assertEqual(list(self.reports_dir.glob("*.json")), [])


if __name__ == "__main__":
    unittest.main()
