"""Run with the optional model lab dependencies."""

import unittest

import numpy as np
from person_eval import decode, match, region, restore, unpad


class PersonEvalTest(unittest.TestCase):
    def test_duplicate_and_miss(self):
        rows = np.array([[0, 0, 1, 1, 0.9], [0, 0, 1, 1, 0.7]])
        truth = np.array([[0, 0, 1, 1], [0, 0, 0.2, 0.2]])
        np.testing.assert_equal(match(rows, truth), [1, 1, 1])
        np.testing.assert_equal(match([], truth), [0, 0, 2])
        np.testing.assert_equal(match(rows, []), [0, 2, 0])

    def test_roi(self):
        rows = np.array([[0.0, 0, 0.2, 1, 0.5], [0.1, 0.1, 0.9, 0.19, 0.5]])
        out = restore(rows, 240, 1040, 1280)
        np.testing.assert_allclose(region(out), [[0.1875, 0, 0.3125, 1, 0.5]])
        self.assertEqual(region(rows), [])

    def test_wide_padding(self):
        rows = np.array([[0, 140, 640, 500, 0.5], [0, 0, 1, 10, 0.9]])
        np.testing.assert_allclose(unpad(rows, 720, 1280), [[0, 0, 1, 1, 0.5]])

    def test_one_to_one_no_nms(self):
        scores = np.zeros((1, 80, 8400))
        boxes = np.zeros((1, 4, 8400))
        boxes[0, 2:, :] = 42
        scores[0, 0, :3] = [0.35, 0.7, 0.8]
        scores[0, 1, 2] = 0.9
        np.testing.assert_allclose(decode([boxes, scores], 0.35)[:, 4], [0.7, 0.35])

    def test_dfl_nms_and_gate(self):
        heads = [np.zeros((1, c, n, n)) for n in [80, 40, 20] for c in [64, 80, 1]]
        heads[1][0, 0, 20, 20:23] = [0.9, 0.8, 0.95]
        heads[2][0, 0, 20, 20:22] = 1
        np.testing.assert_allclose(decode(heads, 0.35), [[104, 104, 224, 224, 0.9]])


if __name__ == "__main__":
    unittest.main()
