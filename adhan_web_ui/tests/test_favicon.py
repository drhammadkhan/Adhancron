from __future__ import annotations

import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))

from fastapi.testclient import TestClient  # noqa: E402

from adhan_web_ui import app as app_module  # noqa: E402

STATIC = Path(__file__).resolve().parents[1] / "static"


class FaviconTests(unittest.TestCase):
    def test_icons_are_served_from_the_root(self):
        client = TestClient(app_module.app)
        ico = client.get("/favicon.ico")
        self.assertEqual(ico.status_code, 200)
        self.assertEqual(ico.headers["content-type"], "image/x-icon")
        self.assertTrue(ico.content.startswith(b"\x00\x00\x01\x00"))
        touch = client.get("/apple-touch-icon.png")
        self.assertEqual(touch.status_code, 200)
        self.assertTrue(touch.content.startswith(b"\x89PNG"))

    def test_pages_link_the_small_icons(self):
        for name in ("index.html", "prayer-times.html", "display.html"):
            html = (STATIC / name).read_text(encoding="utf-8")
            self.assertIn('rel="icon" href="/favicon.ico"', html, name)
            self.assertIn('rel="apple-touch-icon" href="/apple-touch-icon.png"', html, name)


if __name__ == "__main__":
    unittest.main()
