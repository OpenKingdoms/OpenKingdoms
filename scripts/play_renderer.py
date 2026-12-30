"""Start one of two sibling game builds. Pass engine options after --."""
import argparse
import os
from pathlib import Path
import subprocess
import sys

# Returned by main only when the WebGPU platform could not start.
UNAVAILABLE = 78


def main():
    suffix = ".exe" if os.name == "nt" else ""
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--backend", choices=("auto", "webgpu", "opengl"), default="auto")
    parser.add_argument("--gpu", type=Path, default=Path(__file__).with_name("wgpu" + suffix))
    parser.add_argument("--gl", type=Path, default=Path(__file__).with_name("opengl" + suffix))
    parser.add_argument("options", nargs=argparse.REMAINDER)
    args = parser.parse_args()
    options = args.options[1:] if args.options[:1] == ["--"] else args.options
    env = os.environ.copy()
    env.pop("TAK_GL_FALLBACK", None)
    if args.backend != "opengl":
        print("Starting WebGPU", file=sys.stderr, flush=True)
        try:
            status = subprocess.call([args.gpu.resolve(), *options], env=env)
        except OSError as error:
            print(error, file=sys.stderr)
            status = UNAVAILABLE
        if status != UNAVAILABLE or args.backend == "webgpu":
            return status
        print("WebGPU unavailable at startup. Falling back to OpenGL.", file=sys.stderr)
        env["TAK_GL_FALLBACK"] = "1"
    print("Starting OpenGL", file=sys.stderr, flush=True)
    return subprocess.call([args.gl.resolve(), *options, "--renderer", "opengl"], env=env)


if __name__ == "__main__":
    sys.exit(main())
