#!/usr/bin/env python3
"""Tests for pixel-pan-check.py's pure parts (no GPU), on a software model of the pan."""
import importlib.util
import json
from pathlib import Path

import numpy as np

_spec = importlib.util.spec_from_file_location("ppc", Path(__file__).resolve().parent / "pixel-pan-check.py")
ppc = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(ppc)

_WORLD = np.random.default_rng(1).integers(0, 255, (ppc.REFERENCE_H + 64, ppc.REFERENCE_W + 64, 3), np.uint8)


def _capture(cam_x, cam_y, scale=4, width=1280, height=720):
    """What a camera `cam_x` texels right and `cam_y` up sees, upscaled and letterboxed."""
    view = _WORLD[32 - cam_y:32 - cam_y + ppc.REFERENCE_H, 32 + cam_x:32 + cam_x + ppc.REFERENCE_W]
    block = view.repeat(scale, 0).repeat(scale, 1)
    frame = np.zeros((height, width, 4), np.uint8)
    left = (width - block.shape[1]) // 2
    top = height - block.shape[0] - (height - block.shape[0]) // 2
    frame[top:top + block.shape[0], left:left + block.shape[1], :3] = block
    return frame


def _pose(i):
    return [(i * 0.25 + 0.125) / 16, (i * 0.125 + 0.0625) / 16, 5.0]


def _sequence(**kwargs):
    return [(i, _pose(i), _capture(*ppc.camera_texel(_pose(i)), **kwargs)) for i in range(60, 76)]


def test_snapped_pan_passes():
    assert ppc.check_sequence(_sequence()) == []


def test_letterbox_with_odd_remainder_passes():
    assert ppc.check_sequence(_sequence(width=1366, height=769)) == []


def test_late_step_is_reported():
    frames = _sequence()
    index, pose, _ = frames[2]
    x, y = ppc.camera_texel(pose)
    frames[2] = (index, pose, _capture(x - 1, y))
    assert any("shifted by" in f for f in ppc.check_sequence(frames))


def test_uneven_texel_is_reported():
    frames = _sequence()
    frames[3][2][401, 601, :3] ^= 255
    assert any("flat block" in f for f in ppc.check_sequence(frames))


def test_still_camera_does_not_pass():
    still = [(i, _pose(0), _capture(0, 0)) for i in range(4)]
    assert any("still axis" in f for f in ppc.check_sequence(still))


def test_gap_in_frames_is_reported():
    frames = _sequence()
    del frames[5]
    assert any("not consecutive" in f for f in ppc.check_sequence(frames))


def test_blank_capture_does_not_pass():
    blank = np.zeros((720, 1280, 4), np.uint8)
    frames = [(i, pose, blank) for i, pose, _ in _sequence()]
    assert any("did not change" in f for f in ppc.check_sequence(frames))


def test_truncated_capture_is_reported():
    assert ppc.check_frame_range(list(range(60, 76)), 60, 16) == []
    assert ppc.check_frame_range(list(range(60, 70)), 60, 16)
    assert ppc.check_frame_range(list(range(66, 76)), 60, 16)
    assert ppc.check_frame_range([], 60, 16)


def test_scene_matches_the_script():
    scene = json.loads((ppc.ROOT / ppc.SCENE).read_text())
    camera = scene["Entities"][0]["Components"]["Snowstorm::CameraComponent"]
    assert camera["PixelsPerUnit"] == ppc.PIXELS_PER_UNIT
    assert camera["ReferenceResolution"] == [ppc.REFERENCE_W, ppc.REFERENCE_H]
