// SPDX-License-Identifier: Apache-2.0
// The commands that make things: new, build, doctor and the help text. The
// apps `bezel build` makes get an empty copy of this module.
#[axiom] extern "C" fn bezel_write_bundle(dst: String, config: String, manifest: String) -> i64;

pub fn help() {
    println!("Bezel {} · native desktop apps with Clack\n\n  bezel doctor [--json]\n  bezel new <dir>\n  bezel inspect <dir> [--json]\n  bezel ipc-call <dir> <command> <json>\n  bezel run <dir> [options]\n  bezel mirror <dir> [options]\n  bezel build [--release] [--no-bundle] [-o <out>] <dir>\n  bezel update [--check | --skip | --rollback | --auto on|off|status | --notify on|off|status]\n\nRun options (also accepted by built apps):\n  --headless  --eval <js>  --screenshot <png>  --auto-exit-ms <ms>  --devtools\n  --width <px>  --height <px>\n\nMirror options (bezel mirror, or --mirror on a built app): a hidden,\nnon-persistent twin where every side effect is denied\n  --hot-css <file>  --hot-js <file>  --json  --allow-mirror-read <native:cmd>", crate::version());
}

// Ask the compiler that `bezel build` will use, so the report cannot go stale.
pub fn clack_version() -> String {
    let mut args: Vec<String> = Vec::new();
    args.push("--version");
    let compiler = std::env::var("CLACK").unwrap_or("clack");
    let process = std::process::run(compiler, args, std::env::current_dir());
    if !process.ok { return "not found"; }
    process.stdout_str.trim().replace("clack ", "")
}

pub fn doctor(json: bool) {
    let os = std::env::os();
    let mut backend = "GTK3 + WebKit2GTK";
    if os == "macos" { backend = "AppKit + WKWebView"; }
    if os == "windows" { backend = "Win32 + WebView2"; }
    if json {
        let report = "{\"bezel\":" + crate::quote(crate::version()) + ",\"clack\":" + crate::quote(clack_version()) + ",\"capability_engine\":\"1\",\"os\":" + crate::quote(os) + ",\"arch\":" + crate::quote(std::env::arch()) + ",\"backend\":" + crate::quote(backend) + "}";
        println!("{}", report);
    } else {
        println!("Bezel {} · {} / {}\n{}\nClack {} · capability engine v1", crate::version(), os, std::env::arch(), backend, clack_version());
    }
}

pub fn scaffold(dir: String) -> i32 {
    let web = crate::join(dir.clone(), "web");
    if std::fs::exists(dir.clone()) { return crate::fail("target already exists"); }
    let config = "[app]\nname = \"My Bezel App\"\nversion = \"0.1.0\"\n\n[window]\nwidth = 960\nheight = 640\nresizable = true\n\n[security]\ncapabilities = [\"ping\", \"app:info\"]\n";
    let html = "<!doctype html>\n<html lang=\"en\"><meta charset=\"utf-8\"><title>My Bezel App</title>\n<link rel=\"stylesheet\" href=\"style.css\">\n<main><small>BEZEL / 01</small><h1>Hello, desktop.</h1>\n<button>Ping native</button><pre aria-live=\"polite\"></pre></main>\n<script src=\"app.js\"></script></html>\n";
    let js = "const out = document.querySelector('pre');\ndocument.querySelector('button').onclick = async () => {\n  const reply = await window.bezel.invoke('ping', { message: 'Hello' });\n  out.textContent = JSON.stringify(reply, null, 2);\n};\n";
    let css = "body { margin: 0; min-height: 100vh; display: grid; place-items: center; background: #15191f; color: #ecf2fa; font: 18px system-ui; }\nsmall { color: #7bd4c8; letter-spacing: .25em; }\nbutton { font: inherit; padding: .6em 1em; border: 0; border-radius: 12px; background: #7bd4c8; cursor: pointer; }\npre { height: 6em; }\n";
    if std::fs::create_dir_all(web.clone()).is_err() || std::fs::write(crate::join(dir.clone(), "bezel.toml"), config).is_err() || std::fs::write(crate::join(web.clone(), "index.html"), html).is_err() || std::fs::write(crate::join(web.clone(), "app.js"), js).is_err() || std::fs::write(crate::join(web, "style.css"), css).is_err() { return crate::fail("could not create app"); }
    println!("Created {}. Run: bezel run {}", dir, dir);
    0
}

fn stage_sources(home: String, tmp: String) -> bool {
    let mut backend = "platform/linux/bezel_linux.c";
    if std::env::os() == "macos" { backend = "platform/macos/bezel_macos.m"; }
    if std::env::os() == "windows" { backend = "platform/windows/bezel_win.c"; }
    let mut files: Vec<String> = Vec::new();
    files.push("clack.toml");
    files.push("src/main.cl");
    files.push("src/desktop.cl");
    files.push("platform/bezel_platform.h");
    files.push("platform/bezel_update.h");
    files.push(backend);
    for file in files {
        let src = crate::join(home.clone(), file.clone());
        let dst = crate::join(tmp.clone(), file);
        if std::fs::create_dir_all(std::path::parent(dst.clone())).is_err() || std::fs::copy(src, dst).is_err() { return false; }
    }
    // Built apps get no updater and none of the code that builds.
    let none = "pub fn command(args: Vec<String>) -> i32 { 1 }\npub fn before() {}\npub fn after(quiet: bool, ok: bool) {}\n";
    let build = "pub fn help() {}\npub fn doctor(json: bool) {}\npub fn scaffold(dir: String) -> i32 { 1 }\npub fn settings(source: String) -> String { source }\npub fn problem(source: String) -> String { source }\n" +
        "pub fn app(root: String, app: crate::App, config: String, manifest: String, target: String, release: bool, plain: bool, source: String) -> i32 { 1 }\n";
    if std::fs::write(crate::join(tmp.clone(), "src/update.cl"), none).is_err() || std::fs::write(crate::join(tmp.clone(), "src/build.cl"), build).is_err() ||
       std::fs::write(crate::join(tmp.clone(), "src/bundle.cl"), "// Not in an app.\n").is_err() { return false; }
    std::fs::copy(crate::join(home, "platform/bezel_clack_bridge.c"), crate::join(tmp, "platform/bridge_impl.h")).is_ok()
}

// Give each translation unit a private, generated filename. App paths never
// enter TOML or overwrite the staged SDK, even with matching basenames.
fn stage_native(root: String, tmp: String, app: crate::App, release: bool) -> String {
    let own = app.sources.len() == 0 && app.clack.len() == 0;
    // Only Bezel's own code is compiled for size, never the app's.
    let small = own && release && std::env::os() == "macos";
    if own && !small && app.frameworks == "" && app.libs == "" && app.updates == "" { return ""; }
    let file = crate::join(tmp.clone(), "clack.toml");
    let mut project = std::fs::read_to_string(file.clone()).unwrap_or("");
    if project == "" { return "cannot read SDK clack.toml"; }
    if small { project = project.replace("\nc_flags = [", "\nc_flags = [\"-Oz\", "); }
    if app.updates != "" { project = project.replace("\nc_flags = [", "\nc_flags = [\"-DBEZEL_UPDATE_NOTICE=1\", "); }
    if !project.contains("\nc_sources = [") || !project.contains("\nlink_libs = [") ||
       !project.contains("\nc_flags = [") || !project.contains("\nmacos_frameworks = [") {
        return "incompatible Bezel SDK: missing native build settings";
    }
    let mut units = String::new();
    let mut index: usize = 0;
    let mut modules: String = "mod update;\n";
    if app.clack.len() > 0 {
        modules.push_str("mod desktop;\n");
        project = project.replace("\nc_flags = [", "\nc_flags = [\"-DBEZEL_HAS_CLACK_APP=1\", ");
    }
    for path in app.clack {
        let mut src = root.clone();
        for part in path.split("/") {
            src = crate::join(src, part);
            if crate::kind(src.clone()) < 1 { return "missing or unsafe native source: " + path; }
        }
        let unit = std::path::stem(path.clone());
        if crate::kind(src.clone()) != 1 || std::fs::copy(src, crate::join(tmp.clone(), "src/" + unit.clone() + ".cl")).is_err() { return "cannot copy native source: " + path; }
        modules.push_str("mod " + unit + ";\n");
    }
    if modules != "mod update;\n" {
        let program = crate::join(tmp.clone(), "src/main.cl");
        let source = std::fs::read_to_string(program.clone()).unwrap_or("");
        if !source.contains("\nmod update;\n") || std::fs::write(program, source.replace("\nmod update;\n", "\n" + modules)).is_err() { return "incompatible Bezel SDK: cannot add clack_sources"; }
    }
    for path in app.sources {
        let mut src = root.clone();
        for part in path.split("/") {
            src = crate::join(src, part);
            if crate::kind(src.clone()) < 1 { return "missing or unsafe native source: " + path; }
        }
        let ext = if path.ends_with(".m") { "m" } else { "c" };
        let unit = format!("plugin_{}.{}", index, ext);
        if crate::kind(src.clone()) != 1 || std::fs::copy(src, crate::join(tmp.clone(), unit.clone())).is_err() {
            return "cannot copy native source: " + path;
        }
        units.push_str(crate::quote(unit) + ", ");
        index += 1;
    }
    if units != "" {
        project = project.replace("\nc_flags = [", "\nc_flags = [\"-DBEZEL_HAS_APP_PLUGIN=1\", ");
        project = project.replace("\nc_sources = [", "\nc_sources = [" + units);
    }
    project = project.replace("\nmacos_frameworks = [", "\nmacos_frameworks = [" + app.frameworks);
    project = project.replace("\nlink_libs = [", "\nlink_libs = [" + app.libs);
    if std::fs::write(file, project).is_err() { return "cannot write native clack.toml"; }
    ""
}

fn compile_app(home: String, tmp: String, root: String, app: crate::App, config: String, manifest: String, out: String, release: bool, minimum: String) -> i32 {
    if !stage_sources(home, tmp.clone()) { return crate::fail("missing Bezel source SDK; set BEZEL_HOME to the Bezel checkout"); }
    let error = stage_native(root, tmp.clone(), app, release);
    if error != "" { return crate::fail(error); }
    let path = crate::join(tmp.clone(), "platform/bezel_clack_bridge.c");
    if unsafe { bezel_write_bundle(path, config, manifest) } != 0 { return crate::fail("cannot write embedded assets"); }
    let mut compiler = std::env::var("CLACK").unwrap_or("clack");
    let mut argv: Vec<String> = Vec::new();
    if minimum != "" {
        argv.push("MACOSX_DEPLOYMENT_TARGET=" + minimum);
        argv.push(compiler);
        compiler = "/usr/bin/env";
    }
    argv.push("build");
    if release { argv.push("--release"); }
    argv.push("-o");
    argv.push(out.clone());
    argv.push(tmp);
    let process = std::process::run(compiler, argv, std::env::current_dir());
    if !process.ok {
        eprintln!("{}", process.stderr_str);
        return crate::fail("standalone Clack build failed");
    }
    0
}

// A bundle is put together beside the staged sources and moved into place when
// it is whole, so a failed build leaves the last good app alone.
fn build_bundle(root: String, sdk: String, app: crate::App, tmp: String, out: String, b: crate::bundle::Bundle, program: String) -> i32 {
    let work = crate::join(tmp, "bundle");
    let made = crate::join(work.clone(), std::path::file_name(out.clone()));
    if std::fs::create_dir_all(work.clone()).is_err() { return crate::fail("cannot create private staging directory"); }
    let why = crate::bundle::assemble(b, root, sdk, app.name, app.version, program, work.clone(), made.clone());
    if why != "" { return crate::fail(why); }
    let wrong = crate::bundle::install(made, out, work);
    if wrong != "" { return crate::fail(wrong); }
    0
}

pub fn app(root: String, app: crate::App, config: String, manifest: String, target: String, release: bool, plain: bool, source: String) -> i32 {
    let mut b = crate::bundle::read(source);
    let os = std::env::os();
    let can_bundle = os == "macos" || os == "linux";
    if b.wanted && !can_bundle && !plain { eprintln!("bezel: [bundle] is supported on macOS and Linux; building the program"); }
    if plain || !can_bundle { b.wanted = false; }
    let suffix = if os == "linux" { ".AppImage" } else { ".app" };
    let mut out = target;
    if out == "" { out = if b.wanted { app.name.clone() + suffix.clone() } else { "bezel-app" }; }
    b.agent = !app.dock;
    if b.wanted {
        let why = crate::bundle::problem(b.clone(), root.clone(), app.name.clone(), app.version.clone(), app.media);
        if why != "" { return crate::fail(why); }
        if !out.ends_with(suffix.clone()) { return crate::fail("[bundle] makes an app: -o must end in " + suffix + ", or use --no-bundle"); }
        let parent = std::path::parent(out.clone());
        let folder = std::fs::canonicalize(if parent == "" { "." } else { parent });
        if folder == "" { return crate::fail("no such folder: " + std::path::parent(out)); }
        out = crate::join(folder, std::path::file_name(out));
    }
    let bin = std::path::parent(crate::program_path());
    let mut home = std::path::parent(bin.clone());
    if std::fs::exists(crate::join(bin.clone(), "platform/bezel_clack_bridge.c")) {
        home = bin;
    } else if std::fs::exists(crate::join(home.clone(), "share/bezel/platform/bezel_clack_bridge.c")) {
        home = crate::join(home, "share/bezel");
    }
    let sdk = std::env::var("BEZEL_HOME").unwrap_or(home);
    let tmp = crate::stage_dir();
    if tmp == "" { return crate::fail("cannot create private staging directory"); }
    let mut code = 0;
    if b.wanted {
        let program = crate::join(tmp.clone(), "program");
        let min = if os == "macos" { b.minimum.clone() } else { "" };
        code = compile_app(sdk.clone(), tmp.clone(), root.clone(), app.clone(), config, manifest, program.clone(), release, min);
        if code == 0 { code = build_bundle(root, sdk, app, tmp.clone(), out.clone(), b, program); }
    } else { code = compile_app(sdk, tmp.clone(), root, app, config, manifest, out.clone(), release, ""); }
    std::fs::remove_dir_all(tmp);
    if code == 0 { println!("Built {}", out); }
    code
}

// bezel.toml without what only `bezel build` reads, and the check of that part.
pub fn settings(source: String) -> String { crate::bundle::without(source) }
pub fn problem(source: String) -> String { crate::bundle::read(source).error }
