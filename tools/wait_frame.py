"""Wait until a test run has written shots/frame_NNNNN.bmp (or the log shows a fatal error).

Usage: python -I tools/wait_frame.py FRAME [timeout_seconds]
"""
import os
import sys
import time

frame, limit = int(sys.argv[1]), float(sys.argv[2]) if len(sys.argv) > 2 else 300
path = os.path.join("shots", f"frame_{frame:05d}.bmp")
end = time.time() + limit
while time.time() < end:
    if os.path.exists(path):
        time.sleep(1)
        sys.exit(0)
    if os.path.exists("run.log") and "FATAL" in open("run.log", errors="replace").read():
        sys.exit("fatal error in run.log")
    time.sleep(1)
sys.exit("timed out")
