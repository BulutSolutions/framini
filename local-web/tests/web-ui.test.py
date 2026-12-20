"""Fresh headless Chromium regressions against the firmware-only UI fixture.

Run with the webapp-testing with_server.py helper, or start ui-server.mjs and
run: python3 local-web/tests/web-ui.test.py
These tests mock all device APIs; they never contact or modify a real device.
"""
import base64
import hashlib
import json
import os
import unittest
from urllib.parse import urlparse

from playwright.sync_api import sync_playwright, expect

BASE_URL = os.environ.get("FRAMINI_TEST_URL", "http://127.0.0.1:8123")
PNG = base64.b64decode("iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAQAAAC1HAwCAAAAC0lEQVR42mP8/x8AAwMCAO+aJ1sAAAAASUVORK5CYII=")


class WebUiTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.playwright = sync_playwright().start()
        cls.browser = cls.playwright.chromium.launch(headless=True, executable_path=os.environ.get("CHROMIUM_PATH"))

    @classmethod
    def tearDownClass(cls):
        cls.browser.close()
        cls.playwright.stop()

    def setUp(self):
        self.context = self.browser.new_context(viewport={"width": 1100, "height": 900})
        self.page = self.context.new_page()
        self.requests = []
        self.errors = []
        self.page.on("request", lambda request: self.requests.append(request.url))
        self.page.on("pageerror", lambda error: self.errors.append(str(error)))
        self.sd_status = "mounted"
        self.hotspot = False
        self.network_calls = []
        self.offline = False
        self.upload_bytes = bytearray()
        self.upload_spec = None
        self.finalized = False
        self.busy_chunks = False
        self.context.route("**/api/**", self.api)

    def tearDown(self):
        self.context.close()

    def api(self, route):
        request = route.request
        path = urlparse(request.url).path
        status = 200
        body = {"success": True}
        if path == "/api/settings":
            if self.offline:
                status, body = 503, {"error": "Device unavailable"}
            else:
                body = {"hotspot": self.hotspot, "brightness": 50, "imageDuration": 10, "sleepTimeout": 0,
                        "accent": "D5FF3F", "text": "F0EDE1", "dim": "8B9285",
                        "playMode": "all", "sortDescending": False, "transition": "slide",
                        "sdStatus": self.sd_status, "firmwareVersion": "1.1.3", "videoCount": 0}
        elif path == "/api/network":
            self.network_calls.append(request.post_data_json)
        elif path == "/api/videos":
            body = {"videos": []}
        elif path == "/api/themes":
            body = {"themes": []}
        elif path == "/api/playlists":
            body = {"playlists": []}
        elif path == "/api/system/storage":
            body = {"success": True, "totalBytes": 32000000000, "usedBytes": 0, "freeBytes": 32000000000}
        elif path == "/api/playback/status":
            body = {"success": True, "playing": False, "filename": "", "position": 0, "total": 0}
        elif path == "/api/videos/upload/start":
            self.upload_spec = request.post_data_json
            body = {"success": True, "sessionId": "test-upload"}
        elif path == "/api/videos/upload/chunk":
            if self.busy_chunks:
                route.fulfill(status=503, content_type="application/json", body='{"error":"SD card is busy"}')
                return
            self.assertEqual(request.headers["x-upload-session"], "test-upload")
            self.assertEqual(int(request.headers["x-upload-offset"]), len(self.upload_bytes))
            self.upload_bytes.extend(request.post_data_buffer)
            body = {"success": True, "offset": len(self.upload_bytes)}
        elif path == "/api/videos/upload/finalize":
            self.assertEqual(len(self.upload_bytes), self.upload_spec["size"])
            self.assertEqual(hashlib.sha256(self.upload_bytes).hexdigest(), self.upload_spec["sha256"])
            self.finalized = True
        elif path == "/api/videos/upload/cancel":
            body = {"success": True}
        elif path != "/api/system/time":
            status, body = 404, {"error": "Unexpected test API"}
        route.fulfill(status=status, content_type="application/json", body=json.dumps(body))

    def open(self, path="/"):
        self.page.goto(BASE_URL + path, wait_until="networkidle")

    def upload_ready(self):
        self.page.locator("#uploadTab").click()
        expect(self.page.locator("#uploadForm")).to_be_visible()
        expect(self.page.locator("#videoInput")).to_be_enabled()
        expect(self.page.locator("#uploadGate")).to_be_hidden()

    def settings_ready(self):
        self.page.locator("#settingsTab").click()
        expect(self.page.locator("#settingsPanel")).to_be_visible()
        expect(self.page.locator("#brightnessInput")).to_be_enabled()

    def test_firmware_only_tabs_and_photo_upload_without_sd_web_files(self):
        self.open()
        expect(self.page.locator("#libraryContent")).to_be_visible()
        self.upload_ready()
        self.page.locator("#videoInput").set_input_files({"name": "regression.png", "mimeType": "image/png", "buffer": PNG})
        expect(self.page.locator("#startButton")).to_be_enabled()
        self.page.locator("#startButton").click()
        expect(self.page.locator("#phaseLabel")).to_have_text("Complete", timeout=10000)
        self.assertTrue(self.finalized)
        self.assertEqual(self.upload_spec["filename"], "regression.jpg")
        self.assertTrue(self.upload_bytes.startswith(b"\xff\xd8"))
        self.assertTrue(self.upload_bytes.endswith(b"\xff\xd9"))
        expect(self.page.locator("#startButton")).to_be_disabled()
        self.settings_ready()
        self.assertFalse(self.errors)
        self.assertTrue(all(url.startswith(BASE_URL) for url in self.requests))

    def test_network_setup_only_on_hotspot(self):
        self.open("/settings")
        panel = self.page.locator("#networkPanel")
        expect(self.page.locator("#brightnessInput")).to_be_enabled()
        expect(panel).to_be_hidden()
        self.hotspot = True
        self.open("/settings")
        expect(panel).to_be_visible()
        self.page.locator("#networkName").fill("Sample network")
        self.page.locator("#networkPass").fill("sample-only")
        self.page.locator("#saveNetwork").click()
        expect(self.page.locator("#networkResult")).to_contain_text("Saved.")
        expect(self.page.locator("#networkPass")).to_have_value("")
        self.assertEqual(self.network_calls, [dict(ssid="Sample network", password="sample-only", remove=False)])
        self.page.once("dialog", lambda dialog: dialog.dismiss())
        self.page.locator("#forgetAllNetworks").click()
        self.assertEqual(len(self.network_calls), 1)
        self.page.once("dialog", lambda dialog: dialog.accept())
        self.page.locator("#forgetAllNetworks").click()
        expect(self.page.locator("#networkResult")).to_contain_text("All networks forgotten.")
        self.assertEqual(self.network_calls[-1], {"forgetAll": True})
        self.assertEqual(self.errors, [])

    def test_direct_routes_and_lazy_settings(self):
        self.open("/settings")
        expect(self.page.locator("#settingsPanel")).to_be_visible()
        self.assertFalse(any(urlparse(url).path == "/app.js" for url in self.requests))
        self.upload_ready()
        for route in ["/upload", "/upload.html", "/index.html", "/settings.html"]:
            self.open(route)
            if "settings" in route:
                expect(self.page.locator("#settingsPanel")).to_be_visible()
            else:
                self.upload_ready()
        self.assertFalse(self.errors)

    def test_missing_module_preserves_settings_and_reload_recovers(self):
        for module in ["app.js", "canvas-transcoder.js", "media.js", "avi-muxer.js"]:
            with self.subTest(module=module):
                pattern = f"**/{module}"
                self.context.route(pattern, lambda route: route.fulfill(status=404, content_type="application/json", body='{"error":"Not found"}'))
                self.open("/upload")
                expect(self.page.locator("#uploadGate")).to_contain_text("Media tools could not load")
                expect(self.page.locator("#uploadForm")).to_be_hidden()
                self.settings_ready()
                self.context.unroute(pattern)
                self.page.locator("#uploadTab").click()
                self.page.locator("#uploadGate .media-reload").click()
                expect(self.page.locator("#uploadForm")).to_be_visible()
                expect(self.page.locator("#videoInput")).to_be_enabled()

    def test_sd_errors_explain_the_problem_and_recover_without_reload(self):
        statuses = {"mount_failed": "No SD card", "uninitialized": "No SD card",
                    "busy": "SD card busy", "write_protected": "write-protected",
                    "unknown": "Checking SD card"}
        for status, message in statuses.items():
            with self.subTest(status=status):
                self.sd_status = status
                self.open("/upload")
                expect(self.page.locator("#uploadGate")).to_contain_text(message)
                expect(self.page.locator("#uploadForm")).to_be_hidden()
                expect(self.page.locator("#videoInput")).to_be_disabled()
                self.settings_ready()
                self.sd_status = "mounted"
                self.upload_ready()

    def test_disconnection_and_reconnection(self):
        self.offline = True
        self.open("/upload")
        expect(self.page.locator("#uploadGate")).to_contain_text("Device unavailable")
        self.page.locator("#settingsTab").click()
        expect(self.page.locator("#settingsPanel")).to_be_visible()
        expect(self.page.locator("#brightnessInput")).to_be_disabled()
        self.offline = False
        expect(self.page.locator("#brightnessInput")).to_be_enabled(timeout=5000)
        self.upload_ready()

    def test_selected_files_survive_a_transient_sd_lock(self):
        self.open("/upload")
        self.upload_ready()
        self.page.locator("#videoInput").set_input_files({"name": "keep.png", "mimeType": "image/png", "buffer": PNG})
        self.sd_status = "busy"
        expect(self.page.locator("#uploadGate")).to_contain_text("SD card busy", timeout=5000)
        expect(self.page.locator("#uploadForm")).to_be_hidden()
        self.sd_status = "mounted"
        expect(self.page.locator("#uploadForm")).to_be_visible(timeout=5000)
        expect(self.page.locator("#filePrompt")).to_have_text("keep.png")
        expect(self.page.locator("#startButton")).to_be_enabled()

    def test_media_runtime_error_does_not_disable_tabs(self):
        self.context.route("**/app.js", lambda route: route.fulfill(content_type="text/javascript", body='throw new Error("fixture initialization failure");'))
        self.open("/upload")
        expect(self.page.locator("#uploadGate")).to_contain_text("Media tools could not load")
        self.settings_ready()

    def test_cancel_remains_accessible_during_an_active_sd_lock(self):
        self.busy_chunks = True
        self.open("/upload")
        self.upload_ready()
        self.page.locator("#videoInput").set_input_files({"name": "cancel.png", "mimeType": "image/png", "buffer": PNG})
        self.page.locator("#startButton").click()
        expect(self.page.locator("#startButton")).to_contain_text("Cancel batch")
        expect(self.page.locator("#phaseLabel")).to_have_text("Retry")
        self.sd_status = "busy"
        expect(self.page.locator("#uploadGate")).to_contain_text("SD card busy", timeout=5000)
        expect(self.page.locator("#uploadForm")).to_be_visible()
        expect(self.page.locator("#startButton")).to_be_enabled()
        expect(self.page.locator("#videoInput")).to_be_disabled()
        self.page.locator("#startButton").click()
        expect(self.page.locator("#phaseLabel")).to_have_text("Cancel")
        self.sd_status = "mounted"
        expect(self.page.locator("#uploadGate")).to_be_hidden(timeout=5000)
        expect(self.page.locator("#startButton")).to_be_enabled()
        expect(self.page.locator("#filePrompt")).to_have_text("cancel.png")

    def test_keyboard_navigation_still_works_with_missing_media(self):
        self.context.route("**/app.js", lambda route: route.fulfill(status=404, body="Not found"))
        self.open()
        self.page.locator("#libraryTab").focus()
        self.page.keyboard.press("ArrowRight")
        expect(self.page.locator("#uploadTab")).to_be_focused()
        expect(self.page.locator("#uploadPanel")).to_be_visible()
        self.page.keyboard.press("End")
        expect(self.page.locator("#settingsTab")).to_be_focused()
        expect(self.page.locator("#settingsPanel")).to_be_visible()
        self.page.keyboard.press("Home")
        expect(self.page.locator("#libraryTab")).to_be_focused()

    def test_slow_module_has_recovery_message_and_can_finish_later(self):
        self.context.add_init_script("""const realTimeout = window.setTimeout;
            window.setTimeout = (callback, delay, ...args) => realTimeout(callback, delay === 10000 ? 200 : delay, ...args);""")
        self.context.route("**/app.js", lambda route: route.fulfill(content_type="text/javascript", body="await new Promise(resolve => setTimeout(resolve, 1500));"))
        self.open("/upload")
        expect(self.page.locator("#uploadGate")).to_contain_text("Media tools could not load")
        self.settings_ready()
        self.page.locator("#uploadTab").click()
        expect(self.page.locator("#uploadForm")).to_be_visible(timeout=5000)

    def test_no_javascript_still_explains_requirement(self):
        context = self.browser.new_context(java_script_enabled=False)
        try:
            page = context.new_page()
            page.goto(BASE_URL, wait_until="networkidle")
            expect(page.locator("noscript > p")).to_be_visible()
            expect(page.locator("noscript > p")).to_contain_text("Enable JavaScript")
            expect(page.locator("#libraryPanel")).to_be_visible()
        finally:
            context.close()


if __name__ == "__main__":
    unittest.main(verbosity=2)
