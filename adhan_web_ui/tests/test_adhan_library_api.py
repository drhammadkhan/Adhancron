from __future__ import annotations

import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))

from fastapi.testclient import TestClient  # noqa: E402

import adhan_library  # noqa: E402
from adhan_web_ui import app as app_module  # noqa: E402

MP3 = b"ID3" + b"\x00" * 2048


class AdhanLibraryApiTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        root = Path(self.tmp.name)
        self.patches = [
            mock.patch.object(adhan_library, "LIBRARY_DIR", (root / "adhans").resolve()),
            mock.patch.object(adhan_library, "LIBRARY_FILE", root / "adhan_library.json"),
            mock.patch.object(adhan_library, "MIN_FREE_BYTES", 0),
        ]
        for patch in self.patches:
            patch.start()
        self.client = TestClient(app_module.app)

    def tearDown(self):
        for patch in reversed(self.patches):
            patch.stop()
        self.tmp.cleanup()

    def upload(self, name: str) -> str:
        response = self.client.post(f"/api/adhans?name={name}", content=MP3)
        self.assertEqual(response.status_code, 200, response.text)
        return response.json()["adhan"]["id"]

    def test_upload_select_serve_and_delete(self):
        fajr = self.upload("Makkah%20Fajr.mp3")
        other = self.upload("Madinah.mp3")

        selection = self.client.put(
            "/api/adhans/selection", json={"fajr": fajr, "others": "random"}
        ).json()["selection"]
        self.assertEqual(selection, {"fajr": fajr, "others": "random"})

        partial = self.client.get(f"/audio/{fajr}", headers={"Range": "bytes=0-9"})
        self.assertEqual(partial.status_code, 206)
        self.assertEqual(partial.headers["content-range"], f"bytes 0-9/{len(MP3)}")
        self.assertEqual(self.client.get("/audio/prayer-Fajr.mp3").content, MP3)

        with mock.patch.object(app_module, "trigger") as trigger:
            played = self.client.post(f"/api/play?adhan={other}").json()
        self.assertTrue(played["audio_url"].endswith(f"/audio/{other}"))
        trigger.assert_called_once()

        listing = self.client.patch(f"/api/adhans/{other}", json={"rotation": False}).json()
        self.assertFalse(next(a for a in listing["adhans"] if a["id"] == other)["rotation"])

        after_delete = self.client.delete(f"/api/adhans/{fajr}").json()
        self.assertEqual(after_delete["selection"]["fajr"], adhan_library.DEFAULT_AUDIO_FILE)
        self.assertEqual(self.client.get(f"/audio/{fajr}").status_code, 404)

    def test_rejects_bad_requests(self):
        self.assertEqual(self.client.post("/api/adhans?name=x.mp3", content=b"hello").status_code, 400)
        self.assertEqual(
            self.client.put("/api/adhans/selection", json={"fajr": "../secret"}).status_code, 400
        )
        self.assertEqual(
            self.client.delete(f"/api/adhans/{adhan_library.DEFAULT_AUDIO_FILE}").status_code, 400
        )
        self.assertEqual(self.client.get("/audio/..%2Fadhan_library.json").status_code, 404)
        with mock.patch.object(adhan_library, "MAX_FILES", 0):
            self.assertEqual(
                self.client.post("/api/adhans?name=y.mp3", content=MP3).status_code, 507
            )


if __name__ == "__main__":
    unittest.main()
