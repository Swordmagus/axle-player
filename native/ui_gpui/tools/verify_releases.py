"""Deterministic offline tests for the optional release metadata checker."""
import json
import unittest
import check_releases as c


class Checks(unittest.TestCase):
    def test_versions(self):
        self.assertEqual(c.compare("2.8.5 (e57fb9d7d)", "2.8.6"), "review newer release")
        self.assertEqual(c.compare("26.10.0.0", "v26.10"), "numeric match")
        self.assertEqual(c.compare("0.83.0.20-git", "0.83"), "review build provenance")
        self.assertEqual(c.compare("1.2.3", "1.10"), "review newer release")
        self.assertEqual(c.compare("unexpected", "1.10"), "unknown")
        self.assertEqual(c.compare(None, "1.2"), "absent")
        self.assertEqual(c.compare("1.9", None), "unknown")

    def test_source(self):
        raw = dict(draft=False, prerelease=False, tag_name="v1.2")
        self.assertEqual(c.parse("test", json.dumps(raw)), "v1.2")
        for change in (dict(draft=True), dict(prerelease=True), dict(tag_name="nightly")):
            with self.assertRaises(ValueError):
                c.parse("test", json.dumps(raw | change))

    def test_directory(self):
        link = '<a href="vlc-3.0.24-win64.zip">'
        self.assertEqual(c.parse("VLC", link * 2), "3.0.24")
        for text in ("", link + link.replace("24", "25")):
            with self.assertRaises(ValueError):
                c.parse("VLC", text)


if __name__ == "__main__":
    unittest.main()
