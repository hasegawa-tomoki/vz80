#!/usr/bin/env python3
"""Syntax-check the inline scripts of web/index.html with node (if installed) before an ESP32 build / OTA.
A stray `//` on a one-line statement once took the whole Web UI down (2026-11-12). Exit code 1 on a syntax error."""
import os, re, shutil, subprocess, sys, tempfile
here = os.path.dirname(os.path.abspath(__file__)); src = open(os.path.join(here, "web", "index.html"), encoding="utf8").read()
scripts = re.findall(r"<script>(.*?)</script>", src, re.S)
if not scripts: sys.exit("check_web: no inline script found")
node = shutil.which("node")
if not node: print("check_web: node not found, skipped"); sys.exit(0)
with tempfile.NamedTemporaryFile("w", suffix=".js", delete=False, encoding="utf8") as f: f.write("\n".join(scripts)); fn = f.name
r = subprocess.run([node, "--check", fn], capture_output=True, text=True); os.unlink(fn)
if r.returncode: print(r.stderr); sys.exit("check_web: syntax error in web/index.html")
print("check_web: ok (%d scripts)" % len(scripts))
