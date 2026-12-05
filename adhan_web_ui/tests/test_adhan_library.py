from __future__ import annotations

import random
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))

import adhan_library  # noqa: E402

MP3 = b"ID3" + b"\x00" * 64


class AdhanLibraryTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        root = Path(self.tmp.name)
        self.app_dir = root / "app"
        self.app_dir.mkdir()
        (self.app_dir / adhan_library.DEFAULT_AUDIO_FILE).write_bytes(MP3)
        self.patches = [
            mock.patch.object(adhan_library, "APP_DIR", self.app_dir),
            mock.patch.object(adhan_library, "LIBRARY_DIR", (root / "data" / "adhans").resolve()),
            mock.patch.object(adhan_library, "LIBRARY_FILE", root / "data" / "adhan_library.json"),
            mock.patch.object(adhan_library, "MIN_FREE_BYTES", 0),
        ]
        for patch in self.patches:
            patch.start()

    def tearDown(self):
        for patch in reversed(self.patches):
            patch.stop()
        self.tmp.cleanup()

    def test_defaults_match_previous_single_adhan_behaviour(self):
        self.assertEqual([a["id"] for a in adhan_library.list_adhans()], [adhan_library.DEFAULT_AUDIO_FILE])
        for prayer in adhan_library.PRAYER_ORDER:
            self.assertEqual(adhan_library.choose_for_prayer(prayer), adhan_library.DEFAULT_AUDIO_FILE)

    def test_upload_validates_and_names_files_safely(self):
        entry = adhan_library.save_upload(MP3, "../../Makkah Fajr.mp3")
        self.assertRegex(entry["id"], r"^adhan-makkah-fajr-[0-9a-f]{6}\.mp3$")
        self.assertEqual(entry["name"], "Makkah Fajr")
        self.assertTrue((adhan_library.LIBRARY_DIR / entry["id"]).is_file())
        with self.assertRaises(adhan_library.LibraryError):
            adhan_library.save_upload(b"not an mp3", "x.mp3")
        self.assertIsNone(adhan_library.library_path("../adhan_library.json"))

    def test_fajr_is_fixed_and_others_rotate_without_repeating(self):
        fajr = adhan_library.save_upload(MP3, "Fajr")["id"]
        one = adhan_library.save_upload(MP3, "One")["id"]
        two = adhan_library.save_upload(MP3, "Two")["id"]
        adhan_library.set_selection(fajr=fajr, others=adhan_library.RANDOM)

        self.assertEqual(adhan_library.choose_for_prayer("Fajr"), fajr)
        rng = random.Random(1)
        picks = [adhan_library.choose_for_prayer("Dhuhr", rng=rng) for _ in range(20)]
        self.assertNotIn(fajr, picks)
        self.assertTrue(set(picks) <= {adhan_library.DEFAULT_AUDIO_FILE, one, two})
        self.assertTrue(all(a != b for a, b in zip(picks, picks[1:])))

    def test_rotation_flag_and_deletion_fallback(self):
        fajr = adhan_library.save_upload(MP3, "Fajr")["id"]
        other = adhan_library.save_upload(MP3, "Other")["id"]
        adhan_library.update_adhan(adhan_library.DEFAULT_AUDIO_FILE, rotation=False)
        adhan_library.set_selection(fajr=fajr, others=adhan_library.RANDOM)
        self.assertEqual(adhan_library.rotation_pool(), [other])

        adhan_library.delete_adhan(fajr)
        self.assertEqual(adhan_library.get_selection()["fajr"], adhan_library.DEFAULT_AUDIO_FILE)
        with self.assertRaises(adhan_library.LibraryError):
            adhan_library.delete_adhan(adhan_library.DEFAULT_AUDIO_FILE)

    def test_storage_limits_reject_uploads(self):
        with mock.patch.object(adhan_library, "LIBRARY_QUOTA_BYTES", len(MP3) + 10):
            adhan_library.save_upload(MP3, "first")
            with self.assertRaises(adhan_library.LibraryError) as raised:
                adhan_library.save_upload(MP3, "second")
        self.assertEqual(raised.exception.status_code, 507)
        with mock.patch.object(adhan_library, "MAX_FILES", 1):
            with self.assertRaises(adhan_library.LibraryError):
                adhan_library.check_upload_size(10)
        with self.assertRaises(adhan_library.LibraryError) as too_big:
            adhan_library.check_upload_size(adhan_library.MAX_UPLOAD_BYTES + 1)
        self.assertEqual(too_big.exception.status_code, 413)

    def test_placeholder_urls_resolve_to_a_recording(self):
        fajr = adhan_library.save_upload(MP3, "Fajr")["id"]
        adhan_library.set_selection(fajr=fajr)
        self.assertEqual(
            adhan_library.resolve_media_url("http://host:8090/audio/prayer-Fajr.mp3"),
            f"http://host:8090/audio/{fajr}",
        )
        self.assertEqual(
            adhan_library.resolve_media_url("http://host/audio/prayer-Isha.mp3"),
            f"http://host/audio/{adhan_library.DEFAULT_AUDIO_FILE}",
        )
        unchanged = "http://host/audio/adhan_final.mp3"
        self.assertEqual(adhan_library.resolve_media_url(unchanged), unchanged)

    def test_bundled_fajr_adhan_is_the_default_fajr_choice(self):
        (self.app_dir / adhan_library.FAJR_AUDIO_FILE).write_bytes(MP3)
        self.assertEqual(adhan_library.choose_for_prayer("Fajr"), adhan_library.FAJR_AUDIO_FILE)
        self.assertEqual(adhan_library.choose_for_prayer("Asr"), adhan_library.DEFAULT_AUDIO_FILE)
        fajr_entry = next(a for a in adhan_library.list_adhans() if a["id"] == adhan_library.FAJR_AUDIO_FILE)
        self.assertTrue(fajr_entry["builtin"])
        self.assertFalse(fajr_entry["rotation"])
        with self.assertRaises(adhan_library.LibraryError):
            adhan_library.delete_adhan(adhan_library.FAJR_AUDIO_FILE)
        # An owner who picks another Fajr recording keeps that choice.
        other = adhan_library.save_upload(MP3, "Other Fajr")["id"]
        adhan_library.set_selection(fajr=other)
        self.assertEqual(adhan_library.choose_for_prayer("Fajr"), other)

    def test_random_never_picks_a_fajr_recording(self):
        (self.app_dir / adhan_library.FAJR_AUDIO_FILE).write_bytes(MP3)
        uploaded_fajr = adhan_library.save_upload(MP3, "Makkah Fajr")["id"]
        regular = adhan_library.save_upload(MP3, "Madinah")["id"]
        # Even ticked for rotation and not the current Fajr choice, Fajr
        # recordings stay out of the random choice.
        adhan_library.update_adhan(adhan_library.FAJR_AUDIO_FILE, rotation=True)
        adhan_library.set_selection(fajr=adhan_library.DEFAULT_AUDIO_FILE, others=adhan_library.RANDOM)
        rng = random.Random(3)
        picks = {adhan_library.choose_for_prayer("Asr", rng=rng) for _ in range(30)}
        self.assertEqual(picks, {regular})
        flags = {a["id"]: a["fajr_only"] for a in adhan_library.list_adhans()}
        self.assertTrue(flags[uploaded_fajr] and flags[adhan_library.FAJR_AUDIO_FILE])
        self.assertTrue(flags[adhan_library.DEFAULT_AUDIO_FILE])  # chosen for Fajr
        self.assertFalse(flags[regular])

        # With no eligible recording ticked, the regular bundled adhan plays,
        # never a Fajr recording.
        adhan_library.update_adhan(regular, rotation=False)
        adhan_library.set_selection(fajr=adhan_library.FAJR_AUDIO_FILE)
        adhan_library.update_adhan(adhan_library.DEFAULT_AUDIO_FILE, rotation=False)
        self.assertEqual(adhan_library.choose_for_prayer("Isha"), adhan_library.DEFAULT_AUDIO_FILE)

    def test_prayer_audio_url_uses_placeholder_unless_explicit_url_set(self):
        with mock.patch.dict("os.environ", {"ADHAN_AUDIO_BASE_URL": ""}, clear=False):
            url = adhan_library.prayer_audio_url("Maghrib", "http://host:8090")
        self.assertTrue(url.endswith("/audio/prayer-Maghrib.mp3"), url)
        with mock.patch.dict("os.environ", {"ADHAN_AUDIO_URL": "http://cdn/a.mp3"}):
            self.assertEqual(adhan_library.prayer_audio_url("Fajr"), "http://cdn/a.mp3")


if __name__ == "__main__":
    unittest.main()
