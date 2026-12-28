#!/usr/bin/env python3
"""Times each program as checked EMP, chaos EMP, C, C with relaxed float maths, and Rust. Best of 15 runs, in ms."""
import os, shutil, subprocess, tempfile, time
here = os.path.dirname(os.path.abspath(__file__)); emp = os.path.join(here, "../build/emp"); d = tempfile.mkdtemp()
print("%-8s %12s %12s %12s %15s %12s" % ("", "EMP", "EMP chaos", "C -O3", "C -ffast-math", "Rust -O3"))
for name in ("dot", "matrix"):
    src = open(f"{here}/{name}.em").read(); open(f"{d}/p.em", "w").write(src.replace("chaos fn", "fn"))
    f = f"{here}/{name}"
    builds = [[emp, "build", "-O3", f"{d}/p.em", "-o"], [emp, "build", "-O3", f + ".em", "-o"], ["clang", "-O3", f + ".c", "-o"], ["clang", "-O3", "-ffast-math", f + ".c", "-o"]]
    if shutil.which("rustc"): builds.append(["rustc", "-C", "opt-level=3", f + ".rs", "-o"])
    exes = []
    for i, b in enumerate(builds): exes.append(f"{d}/{name}{i}"); subprocess.run(b + [exes[-1]], check=True)
    outs = {subprocess.run([e], capture_output=True, text=True, check=True).stdout.strip() for e in exes}
    assert len(outs) == 1, outs
    best = [9e9] * len(exes)
    for _ in range(15):
        for i, e in enumerate(exes):
            t = time.perf_counter(); subprocess.run([e], capture_output=True); best[i] = min(best[i], (time.perf_counter() - t) * 1000)
    print("%-8s %12.1f %12.1f %12.1f %15.1f" % (name, *best[:4]), "%12.1f" % best[4] if len(best) > 4 else "")
shutil.rmtree(d)
