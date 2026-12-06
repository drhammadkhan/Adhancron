import pathlib
import unittest
from html.parser import HTMLParser


ROOT = pathlib.Path(__file__).resolve().parents[1]
WEB = ROOT / "main" / "web"


class PageParser(HTMLParser):
    def __init__(self):
        super().__init__()
        self.ids = []
        self.names = []
        self.stylesheets = []
        self.scripts = []

    def handle_starttag(self, tag, attrs):
        values = dict(attrs)
        if values.get("id"):
            self.ids.append(values["id"])
        if values.get("name"):
            self.names.append(values["name"])
        if tag == "link" and values.get("rel") == "stylesheet":
            self.stylesheets.append(values.get("href"))
        if tag == "script" and values.get("src"):
            self.scripts.append(values["src"])


def parse_page(name):
    parser = PageParser()
    parser.feed((WEB / name).read_text())
    return parser


class WebAssetsTest(unittest.TestCase):
    def test_assets_are_small_enough_for_embedded_serving(self):
        for path in WEB.iterdir():
            self.assertLess(path.stat().st_size, 24 * 1024, path.name)

    def test_pages_use_only_embedded_styles_and_scripts(self):
        for name in ("index.html", "wifi.html", "location.html"):
            page = parse_page(name)
            self.assertEqual(page.stylesheets, ["/ui.css"])
            self.assertEqual(page.scripts, ["/ui.js"])

    def test_ids_are_unique_on_each_page(self):
        for name in ("index.html", "wifi.html", "location.html"):
            ids = parse_page(name).ids
            self.assertEqual(len(ids), len(set(ids)), name)

    def test_dashboard_posts_every_saved_setting(self):
        names = set(parse_page("index.html").names)
        expected = {
            "step", "output", "cast_device_id", "cast_device_name",
            "dlna_device_url", "dlna_device_name", "volume", "fajr",
            "dhuhr", "asr", "maghrib", "isha", "ramadan_start",
            "ramadan_end", "eid_fitr", "eid_adha", "eid_takbeer_start",
            "eid_takbeer_end", "eid_takbeer_interval", "automatic_updates",
            "display_style",
            "device_hostname",
            "fajr_override", "fajr_time",
            "dhuhr_override", "dhuhr_time",
            "asr_override", "asr_time",
            "maghrib_override", "maghrib_time",
            "isha_override", "isha_time",
        }
        self.assertTrue(expected.issubset(names))

    def test_prayer_overrides_have_complete_controls(self):
        page = parse_page("index.html")
        ids = set(page.ids)
        for prayer in ("fajr", "dhuhr", "asr", "maghrib", "isha"):
            self.assertIn(f"{prayer}-calculated", ids)
            self.assertIn(f"{prayer}-override", ids)
            self.assertIn(f"{prayer}-time", ids)

        script = (WEB / "app.js").read_text()
        self.assertIn("populatePrayerOverrides", script)
        self.assertIn("syncPrayerOverride", script)
        self.assertIn("prayer.custom", script)

    def test_adhan_library_controls_are_wired(self):
        ids = set(parse_page("index.html").ids)
        for element in (
            "adhan-library", "library-fajr", "library-others",
            "library-list", "library-storage", "library-audio",
            "library-upload", "library-notice",
        ):
            self.assertIn(element, ids)
        script = (WEB / "library.js").read_text()
        for endpoint in (
            "/api/adhans", "/api/adhans/select", "/api/adhans/rotation",
            "/api/adhans/delete", "/api/play?name=",
        ):
            self.assertIn(endpoint, script)
        # Library controls save immediately, so they must not raise the
        # settings form's unsaved-changes dock.
        self.assertIn("stopPropagation", script)
        cmake = (ROOT / "main" / "CMakeLists.txt").read_text()
        self.assertIn("web/library.js", cmake)
        self.assertIn("adhan_library.c", cmake)

    def test_hidden_file_inputs_do_not_cover_upload_buttons(self):
        # The general input style (width 100%, padding) must not apply to
        # the hidden file inputs, or they cover the Upload buttons.
        css = (WEB / "app.css").read_text()
        rule = next(line for line in css.splitlines()
                    if line.startswith('input:not([type="checkbox"])'))
        self.assertIn(":not([type=file])", rule)
        self.assertIn(".file-button input { position: absolute; width: 1px;", css)
        script = (WEB / "library.js").read_text()
        self.assertIn("Ready to upload", script)

    def test_every_page_has_a_favicon_that_is_embedded_and_served(self):
        for name in ("index.html", "wifi.html", "location.html"):
            html = (WEB / name).read_text()
            self.assertIn('rel="icon" type="image/png" href="/favicon.png"', html)
            self.assertIn('rel="apple-touch-icon" href="/apple-touch-icon.png"', html)
        for icon in ("favicon.png", "apple-touch-icon.png"):
            self.assertTrue((WEB / icon).read_bytes().startswith(b"\x89PNG"))
            self.assertIn(f"web/{icon}", (ROOT / "main" / "CMakeLists.txt").read_text())
        server = (ROOT / "main" / "web_server.c").read_text()
        for uri in ("/favicon.png", "/favicon.ico", "/apple-touch-icon.png"):
            self.assertIn(f'.uri = "{uri}"', server)

    def test_mobile_save_dock_is_viewport_centred(self):
        css = (WEB / "app.css").read_text()
        self.assertIn(".save-dock {", css)
        self.assertIn("transform: translateX(-50%)", css)
        self.assertIn("env(safe-area-inset-bottom", css)


if __name__ == "__main__":
    unittest.main()
