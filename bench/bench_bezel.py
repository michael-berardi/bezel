#!/usr/bin/env python3
"""
Reproducible Bezel (Clack 0.2.0 + native OS WebView) benchmark harness.
Optionally compares against any Tauri 2 Cargo project passed via --tauri-dir.
"""
import argparse, json, os, platform, shutil, statistics, subprocess, sys, time

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))
BEZEL = os.path.join(ROOT, "build", "bezel")
CLACK = os.environ.get("CLACK") or shutil.which("clack") or "clack"
TMP = os.path.join(ROOT, "bench", "tmp")
RESULTS = os.path.join(ROOT, "bench", "results")

def run(cmd, cwd=None, check=True):
    t0 = time.perf_counter_ns()
    p = subprocess.run(cmd, cwd=cwd, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
    dt = (time.perf_counter_ns() - t0) / 1e6
    if check and p.returncode != 0:
        raise RuntimeError(f"cmd failed ({p.returncode}): {cmd}\nstdout:\n{p.stdout}\nstderr:\n{p.stderr}")
    return dt, p.stdout, p.stderr

def run_with_rss(cmd, cwd=None):
    t0 = time.perf_counter_ns()
    p = subprocess.run(["/usr/bin/time", "-l"] + cmd, cwd=cwd, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
    dt = (time.perf_counter_ns() - t0) / 1e6
    if p.returncode != 0:
        raise RuntimeError(f"cmd failed: {cmd}\n{p.stderr}")
    rss = 0
    for line in p.stderr.splitlines():
        if "maximum resident set size" in line:
            rss = int(line.strip().split()[0])
            break
    return dt, rss, p.stdout

def stats(xs):
    s = sorted(xs)
    return {"n": len(s), "median_ms": round(statistics.median(s), 2), "min_ms": round(s[0], 2), "max_ms": round(s[-1], 2), "samples_ms": [round(x, 2) for x in xs]}

def dir_bytes(path):
    tot = 0
    if not os.path.exists(path): return 0
    for r, _, fs in os.walk(path):
        for f in fs:
            fp = os.path.join(r, f)
            if not os.path.islink(fp): tot += os.path.getsize(fp)
    return tot

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--tauri-dir", default=None, help="Optional path to a Tauri 2 src-tauri directory to benchmark")
    ap.add_argument("--tauri-bin", default=None, help="Binary name inside target/release/ for --tauri-dir")
    args = ap.parse_args()

    os.makedirs(RESULTS, exist_ok=True)
    shutil.rmtree(TMP, ignore_errors=True)
    os.makedirs(TMP, exist_ok=True)

    bezel_shell_bin = os.path.join(TMP, "bezel_shell")
    shell_builds = [run([CLACK, "build", "--release", "--no-cache", "-o", bezel_shell_bin, ROOT])[0] for _ in range(3)]
    run(["strip", "-x", bezel_shell_bin], check=False)
    shell_size = os.path.getsize(bezel_shell_bin)

    app_copy = os.path.join(TMP, "hello_desktop")
    shutil.copytree(os.path.join(ROOT, "examples", "hello_desktop"), app_copy)
    app_bin = os.path.join(TMP, "hello_desktop_bin")
    app_builds = [run([BEZEL, "build", "--release", "-o", app_bin, app_copy])[0] for _ in range(5)]
    idx_html = os.path.join(app_copy, "web", "index.html")
    orig_html = open(idx_html).read()
    app_edits = []
    for i in range(5):
        open(idx_html, "w").write(orig_html.replace("Bezel", f"Bezel-{i}", 1))
        app_edits.append(run([BEZEL, "build", "--release", "-o", app_bin, app_copy])[0])
    open(idx_html, "w").write(orig_html)
    run([BEZEL, "build", "--release", "-o", app_bin, app_copy])
    app_repo_disk = dir_bytes(app_copy)
    run(["strip", "-x", app_bin], check=False)
    app_size = os.path.getsize(app_bin)

    ipc_times, ipc_rss = [], []
    for _ in range(5):
        dt, rss, out = run_with_rss([app_bin, "--headless", "--eval", "await window.bezel.invoke('ping', {n: 21})"])
        assert '"pong":true' in out, f"unexpected IPC out: {out}"
        ipc_times.append(dt); ipc_rss.append(rss)

    tauri_result = None
    if args.tauri_dir and os.path.exists(args.tauri_dir):
        t_copy = os.path.join(TMP, "tauri_app")
        shutil.copytree(args.tauri_dir, t_copy, ignore=shutil.ignore_patterns("target"))
        cold_ms, _, _ = run(["cargo", "build", "--release"], cwd=t_copy)
        t_target = os.path.join(t_copy, "target")
        bin_name = args.tauri_bin or os.path.basename(os.path.dirname(os.path.abspath(args.tauri_dir)))
        t_bin = os.path.join(t_target, "release", bin_name)
        raw_sz = os.path.getsize(t_bin) if os.path.exists(t_bin) else 0
        stripped_sz = raw_sz
        if os.path.exists(t_bin):
            shutil.copy2(t_bin, t_bin + ".stripped")
            run(["strip", "-x", t_bin + ".stripped"], check=False)
            stripped_sz = os.path.getsize(t_bin + ".stripped")
        src_rs = os.path.join(t_copy, "src", "main.rs")
        if not os.path.exists(src_rs): src_rs = os.path.join(t_copy, "src", "lib.rs")
        open(src_rs, "a").write("\n#[allow(dead_code)] const _EDIT_BENCH: u64 = 42;\n")
        edit_ms, _, _ = run(["cargo", "build", "--release"], cwd=t_copy)
        tauri_result = {
            "app": f"Tauri 2 ({bin_name}, default --release)",
            "cold_release_build_ms": round(cold_ms, 2),
            "edit_release_rebuild_ms": round(edit_ms, 2),
            "target_dir_bytes": dir_bytes(t_target),
            "release_binary_bytes": raw_sz,
            "stripped_binary_bytes": stripped_sz,
        }

    out_data = {
        "meta": {
            "date": time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime()),
            "os": platform.platform(),
            "machine": platform.machine(),
            "cpu_count": os.cpu_count(),
            "clack": run([CLACK, "--version"])[1].strip(),
            "bezel": run([BEZEL, "--version"])[1].strip(),
        },
        "bezel_shell": {"cold_release_build": stats(shell_builds), "stripped_binary_bytes": shell_size},
        "bezel_hello_desktop": {
            "standalone_release_build": stats(app_builds),
            "web_edit_release_rebuild": stats(app_edits),
            "project_disk_bytes": app_repo_disk,
            "stripped_standalone_binary_bytes": app_size,
            "headless_wkwebview_ipc_roundtrip": stats(ipc_times),
            "headless_wkwebview_peak_rss_bytes": int(statistics.median(ipc_rss)),
        },
        "tauri2_baseline": tauri_result,
    }
    out_path = os.path.join(RESULTS, "apple-silicon-arm64.json")
    open(out_path, "w").write(json.dumps(out_data, indent=2) + "\n")
    shutil.rmtree(TMP, ignore_errors=True)
    print(f"Wrote {out_path}")

if __name__ == "__main__":
    main()
