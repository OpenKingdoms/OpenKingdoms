"""Run with python3 scripts/test_play_renderer.py. No game data or GPU required."""
import contextlib
import io
import unittest
from unittest.mock import patch

import play_renderer


class BackendChoice(unittest.TestCase):
    def run_pair(self, mode, results):
        args = ["play", "--backend", mode, "--", "--map", "Two Castles", "--view3d"]
        with patch("sys.argv", args), patch("subprocess.call", side_effect=results) as launch:
            with contextlib.redirect_stderr(io.StringIO()):
                status = play_renderer.main()
        return status, launch.call_args_list

    def test_auto_keeps_working_backend(self):
        status, calls = self.run_pair("auto", [0])
        self.assertEqual((status, len(calls)), (0, 1))
        self.assertEqual(calls[0].args[0][1:], ["--map", "Two Castles", "--view3d"])

    def test_startup_fallback_once(self):
        for cause in [FileNotFoundError(), play_renderer.UNAVAILABLE]:
            with self.subTest(cause=cause):
                status, calls = self.run_pair("auto", [cause, 0])
                self.assertEqual((status, len(calls)), (0, 2))
                self.assertEqual(calls[0].args[0][1:], calls[1].args[0][1:-2])
                self.assertEqual(calls[1].args[0][-2:], ["--renderer", "opengl"])
                self.assertEqual(calls[1].kwargs["env"]["TAK_GL_FALLBACK"], "1")

    def test_no_restart_on_game_failure(self):
        for code in (1, 2, -11):
            status, calls = self.run_pair("auto", [code])
            self.assertEqual((status, len(calls)), (code, 1))

    def test_forced_paths(self):
        status, calls = self.run_pair("webgpu", [play_renderer.UNAVAILABLE])
        self.assertEqual((status, len(calls)), (play_renderer.UNAVAILABLE, 1))
        status, calls = self.run_pair("opengl", [0])
        self.assertEqual((status, len(calls)), (0, 1))
        self.assertEqual(calls[0].args[0][-2:], ["--renderer", "opengl"])
        self.assertNotIn("TAK_GL_FALLBACK", calls[0].kwargs["env"])


if __name__ == "__main__":
    unittest.main()
