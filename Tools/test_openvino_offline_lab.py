import unittest
import numpy as np
from openvino_offline_lab import compare, patterns, percentile, summary


class OfflineLabTests(unittest.TestCase):
    def test_percentile(self):
        self.assertEqual(percentile([4, 1, 2, 3], 50), 2.5)
        self.assertEqual(summary([2.0])["p99_ms"], 2.0)
        with self.assertRaises(ValueError):
            summary([float("nan")])

    def test_patterns(self):
        a, b = patterns((1, 16))
        x, y = patterns((1, 16))
        np.testing.assert_array_equal(a, x)
        np.testing.assert_array_equal(b, y)
        self.assertFalse(np.array_equal(a, b))
        np.testing.assert_allclose(a + b, 1)
        with self.assertRaises(ValueError):
            patterns((0, 16))

    def test_compare(self):
        a = np.array([1.0, 2.0])
        self.assertTrue(compare([a], [a + 0.0001], 0.001, 0)["passed"])
        self.assertFalse(compare([a], [a + 0.01], 0.001, 0)["passed"])
        self.assertFalse(compare([a], [np.array([1.0])], 0, 0)["passed"])
        self.assertFalse(compare([a], [np.array([1.0, np.nan])], 0, 0)["passed"])
        self.assertFalse(compare([a], [], 0, 0)["passed"])


if __name__ == "__main__":
    unittest.main()
