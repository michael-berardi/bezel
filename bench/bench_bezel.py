#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Bezel vs. stock Tauri 2 on this Mac.

Each side starts from its own official starter (`bezel new`, and
`create-tauri-app --template vanilla`) with that starter's release settings.
Two things change: both apps show bench/page, and the Bezel window is set to
the Tauri starter's 800x600. Runs alternate between the two so background load
hits both. Rust crates are downloaded before any timer starts.
Bezel's binary is written next to its project; Tauri's stays in target/.

  python3 bench/bench_bezel.py            # Bezel only
  python3 bench/bench_bezel.py --tauri    # also builds Tauri (npm, cargo, ~10 min)

The launch runs show nothing: window_probe loads window_shim.m into both apps,
which makes their windows transparent. That is the only change to either app.
Each pair of launches runs one app right after the other, and the order swaps
every time. --launches-only measures those rows again with the Tauri app a
--keep run left in bench/tmp, and keeps the build rows in the results file with
the versions they were measured on.
"""
import argparse, json, os, pathlib, platform, random, shutil, statistics, subprocess, time

ROOT = pathlib.Path(__file__).resolve().parent.parent
BENCH = ROOT / "bench"
TMP = BENCH / "tmp"
PAGE = BENCH / "page"
BEZEL = ROOT / "build" / "bezel"
CLACK = os.environ.get("CLACK") or shutil.which("clack") or "clack"
CREATE_TAURI_APP = "4.7.5"

# Private caches: "first build" means an empty Clack cache and an empty target/.
ENV = {k: v for k, v in os.environ.items() if not k.startswith(("CARGO_", "RUSTC", "RUSTFLAGS", "SCCACHE"))}
ENV.pop("BEZEL_HOME", None)  # always the SDK in this checkout
ENV.update(CLACK=CLACK, CLACK_CACHE_DIR=str(TMP / "clack-cache"), CARGO_HOME=str(TMP / "cargo-home"),
           npm_config_cache=str(TMP / "npm-cache"), npm_config_update_notifier="false")


def run(cmd, cwd=TMP):
    cmd = [str(c) for c in cmd]
    start = time.perf_counter()
    p = subprocess.run(cmd, cwd=cwd, env=ENV, capture_output=True, text=True)
    ms = (time.perf_counter() - start) * 1000
    if p.returncode:
        raise SystemExit(f"failed ({p.returncode}): {' '.join(cmd)}\n{p.stdout[-2000:]}\n{p.stderr[-4000:]}")
    return ms, p.stdout.strip()


def stats(samples):
    return {"n": len(samples), "median_ms": round(statistics.median(samples), 1),
            "min_ms": round(min(samples), 1), "max_ms": round(max(samples), 1),
            "samples_ms": [round(s, 1) for s in samples]}


def ratio(bezel, tauri):
    """Bezel's median over Tauri's, with a 95% interval from resampling the pairs."""
    rng, pairs = random.Random(1), list(zip(bezel, tauri))
    of = lambda rows: statistics.median(b for b, _ in rows) / statistics.median(t for _, t in rows)
    draws = sorted(of(rng.choices(pairs, k=len(pairs))) for _ in range(10000))
    return {"pairs": len(pairs), "bezel_over_tauri": round(of(pairs), 3), "ci95": [round(draws[249], 3), round(draws[9749], 3)],
            "bezel_lower_in_pairs": sum(b < t for b, t in pairs)}


def disk(path):
    """File bytes, counting hard links once."""
    seen, total = set(), 0
    for folder, _, files in os.walk(path):
        for name in files:
            st = os.lstat(os.path.join(folder, name))
            if (st.st_dev, st.st_ino) not in seen:
                seen.add((st.st_dev, st.st_ino))
                total += st.st_size
    return total


class App:
    def __init__(self, name, web, binary, build, wipe):
        self.name, self.web, self.binary, self.build, self.wipe = name, web, binary, build, wipe
        self.first, self.edits, self.launches = [], [], []
        shutil.rmtree(web)
        shutil.copytree(PAGE, web)

    def edit(self, i):
        html = (PAGE / "index.html").read_text()
        (self.web / "index.html").write_text(html.replace("Hello, desktop.", f"Hello, desktop {i}."))

    def report(self):
        out = {"first_release_build": stats(self.first), "edit_release_rebuild": stats(self.edits)} if self.edits else {}
        out["binary_bytes"] = self.binary.stat().st_size
        if self.launches:
            mem = [r["footprint_bytes"] for r in self.launches]
            out["launch_to_window"] = stats([r["window_ms"] for r in self.launches])
            out["launch_to_first_contentful_paint"] = stats([r["paint_ms"] for r in self.launches])
            out["memory_footprint"] = {"n": len(mem), "median_bytes": int(statistics.median(mem)), "samples_bytes": mem,
                                       "samples_processes": [r["processes"] for r in self.launches]}
        return out


def make_bezel():
    project = TMP / "bezel-app"
    run([BEZEL, "new", project])
    config = project / "bezel.toml"
    config.write_text(config.read_text().replace("width = 960", "width = 800").replace("height = 640", "height = 600"))
    binary = TMP / "bezel-app-bin"
    return App("bezel", project / "web", binary, lambda: run([BEZEL, "build", "--release", "-o", binary, project])[0],
               lambda: shutil.rmtree(TMP / "clack-cache", ignore_errors=True))


def make_tauri(reuse):
    if reuse and not (TMP / "tauri-app/src-tauri/target/release/tauri-app").exists():
        raise SystemExit("--launches-only needs the Tauri app that --tauri --keep leaves in bench/tmp")
    if not reuse:
        run(["npx", "--yes", f"create-tauri-app@{CREATE_TAURI_APP}", "tauri-app", "--manager", "npm",
             "--template", "vanilla", "--identifier", "com.example.bench", "--yes"])
    project = TMP / "tauri-app"
    if not reuse:
        run(["npm", "install", "--no-audit", "--no-fund"], project)
        run(["cargo", "fetch"], project / "src-tauri")
    target = project / "src-tauri" / "target"
    cli = project / "node_modules" / ".bin" / "tauri"
    return App("tauri", project / "src", target / "release" / "tauri-app",
               lambda: run([cli, "build", "--no-bundle"], project)[0], lambda: shutil.rmtree(target, ignore_errors=True))


def tauri_versions():
    lock = (TMP / "tauri-app" / "src-tauri" / "Cargo.lock").read_text()
    crate = lock.split('name = "tauri"\nversion = "')[1].split('"')[0]
    return {"tauri": crate, "tauri_cli": run([TMP / "tauri-app/node_modules/.bin/tauri", "--version"])[1].split()[-1],
            "create_tauri_app": CREATE_TAURI_APP, "rustc": run(["rustc", "--version"])[1],
            "lockfile_packages": lock.count("[[package]]")}


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--tauri", action="store_true", help="also build and measure the stock Tauri 2 starter")
    ap.add_argument("--keep", action="store_true", help="keep bench/tmp")
    ap.add_argument("--launches-only", action="store_true", help="keep the recorded build rows; needs bench/tmp from --tauri --keep")
    ap.add_argument("--pairs", type=int, default=30, help="launches of each app after 2 warm-up launches (default 30)")
    args = ap.parse_args()
    only = args.launches_only
    args.tauri |= only
    for path in [TMP / "bezel-app", TMP / "clack-cache"] if only else [TMP]:
        shutil.rmtree(path, ignore_errors=True)
    TMP.mkdir(parents=True, exist_ok=True)
    load = [os.getloadavg()[0]]

    apps = [make_bezel()] + ([make_tauri(only)] if args.tauri else [])
    source = disk(TMP / "bezel-app")
    if only:
        apps[0].build()
    for i in range(0 if only else 3):
        for app in apps:
            app.wipe()
            app.first.append(app.build())
            print(f"{app.name}: first build {app.first[-1]:.0f} ms", flush=True)
        load.append(os.getloadavg()[0])
    bezel_disk = {"written_in_project_bytes": disk(TMP / "bezel-app") - source, "shared_cache_bytes": disk(TMP / "clack-cache")}
    tauri_disk = {"target_dir_bytes": disk(TMP / "tauri-app" / "src-tauri" / "target")}
    for i in range(0 if only else 5):
        for app in apps:
            app.edit(i)
            app.edits.append(app.build())
            print(f"{app.name}: rebuild {app.edits[-1]:.0f} ms", flush=True)
        load.append(os.getloadavg()[0])

    ping = [str(TMP / "bezel-app-bin"), "--headless", "--eval", "await window.bezel.invoke('ping', {n: 21})"]
    headless = []
    for _ in range(5):
        ms, out = run(ping)
        assert '"pong":true' in out, out
        headless.append(ms)

    rejected = 0
    if platform.system() == "Darwin":
        probe, shim = TMP / "window_probe", TMP / "window_shim.dylib"
        run(["clang", "-O2", "-framework", "ApplicationServices", "-o", probe, BENCH / "window_probe.c"])
        run(["clang", "-dynamiclib", "-O2", "-fobjc-arc", "-framework", "Cocoa", "-framework", "WebKit", "-o", shim, BENCH / "window_shim.m"])
        for i in range(-2, args.pairs):
            while True:  # an incomplete sample drops its pair
                pair = {}
                for app in apps[::-1] if i % 2 else apps:
                    p = subprocess.run([probe, "3000", shim, app.binary], env=ENV, capture_output=True, text=True)
                    if p.returncode:
                        break
                    pair[app.name] = json.loads(p.stdout)
                if len(pair) == len(apps):
                    break
                rejected += 1
                print(f"pair rejected, {app.name}: {p.stderr.strip()}", flush=True)
                if rejected > 5:
                    raise SystemExit("too many incomplete samples")
            for app in apps if i >= 0 else []:
                app.launches.append(pair[app.name])
                print(f"{app.name}: {pair[app.name]}", flush=True)
            load.append(os.getloadavg()[0])

    data = {
        "meta": {
            "date": time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime()), "os": platform.platform(),
            "machine": platform.machine(), "cpu_count": os.cpu_count(), "bezel": run([BEZEL, "--version"])[1].split()[-1],
            "clack": run([CLACK, "--version"])[1].split()[-1], "load_average": [round(x, 1) for x in load],
        },
        "bezel": {**apps[0].report(), "headless_ipc_roundtrip": stats(headless)},
    }
    if args.tauri:
        data["meta"].update(tauri_versions())
        data["tauri"] = apps[1].report()
        if apps[0].launches:
            data["launch_comparison"] = {"warm_up_launches": 2, "rejected_pairs": rejected, **{
                name: ratio(*([row[key] for row in app.launches] for app in apps))
                for name, key in (("launch_to_window", "window_ms"), ("launch_to_first_contentful_paint", "paint_ms"),
                                  ("memory_footprint", "footprint_bytes"))}}
    system, machine = platform.system().lower(), platform.machine()
    arch = "apple-silicon-arm64" if (system, machine) == ("darwin", "arm64") else f"{system}-{machine}"
    out = BENCH / "results" / f"{arch}.json"
    if only:
        old = json.loads(out.read_text())
        data["meta"]["build_rows_measured"] = old["meta"].get("build_rows_measured") or {
            k: old["meta"][k] for k in ("date", "bezel", "clack", "tauri")}
        for name in ("bezel", "tauri"):
            data[name].update({k: old[name][k] for k in ("first_release_build", "edit_release_rebuild", "disk")})
    else:
        data["bezel"]["disk"] = bezel_disk
        if args.tauri:
            data["tauri"]["disk"] = tauri_disk
    if args.tauri:
        out.write_text(json.dumps(data, indent=2) + "\n")
        print(f"Wrote {out}")
    else:
        print(json.dumps(data, indent=2))
    if not args.keep:
        shutil.rmtree(TMP)


if __name__ == "__main__":
    main()
