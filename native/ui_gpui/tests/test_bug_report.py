import unittest

from VerifyBugReport import check_cadence


class CadenceTests(unittest.TestCase):
    @staticmethod
    def heartbeat(ms, category="journal"):
        return {"category": category, "event": "heartbeat", "elapsed_ms": ms}

    def test_valid_jitter(self):
        first, second = 10014, 20009
        rows = [self.heartbeat(first), self.heartbeat(15000, "developer"), self.heartbeat(second)]
        self.assertEqual(check_cadence(rows), [first, second])

    def test_bad_cadence(self):
        for condition, second in (("missed beat", self.heartbeat(30000)),
                                  ("boolean time", self.heartbeat(True)),
                                  ("other category", self.heartbeat(20000, "developer"))):
            with self.subTest(condition), self.assertRaises(ValueError):
                check_cadence([self.heartbeat(10000), second])


if __name__ == "__main__":
    unittest.main()
