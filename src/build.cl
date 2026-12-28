// SPDX-License-Identifier: Apache-2.0
// The commands that make things: new, build, doctor and the help text. The
// apps `bezel build` makes get an empty copy of this module.
#[axiom] extern "C" fn bezel_write_bundle(dst: String, config: String, manifest: String) -> i64;

pub fn help() {
    println!("Bezel {} · native desktop apps with Clack\n\n  bezel doctor [--json]\n  bezel new <dir>\n  bezel inspect <dir> [--json]\n  bezel ipc-call <dir> <command> <json>\n  bezel run <dir> [options]\n  bezel mirror <dir> [options]\n  bezel build [--target <triple>] [--release] [--no-bundle] [-o <out>] <dir>\n  bezel bundle [--target <triple>] [--release] [-o <out>] <dir>\n  bezel update [--check | --skip | --rollback | --auto on|off|status | --notify on|off|status]\n\nRun options (also accepted by built apps):\n  --headless  --eval <js>  --screenshot <png>  --auto-exit-ms <ms>  --devtools\n  --width <px>  --height <px>\n\nMirror options (bezel mirror, or --mirror on a built app): a hidden,\nnon-persistent twin where every side effect is denied\n  --hot-css <file>  --hot-js <file>  --json  --allow-mirror-read <native:cmd>", crate::version());
}

// A lookup must not install anything: doctor and the updater use it too.
fn find_clack() -> String {
    let override = std::env::var("CLACK");
    if override.is_some() { return override.unwrap(); }
    let windows = std::env::os() == "windows";
    let file = if windows { "clack.exe" } else { "clack" };
    let sep = if windows { ";" } else { ":" };
    for dir in std::env::var("PATH").unwrap_or("").split(sep) {
        if std::fs::is_file(crate::join(dir, file.clone())) { return "clack"; }
    }
    let home = std::env::home_dir();
    if home != "" {
        let path = crate::join(crate::join(home, ".local/bin"), file);
        if std::fs::is_file(path.clone()) { return path; }
    }
    ""
}

fn compiler_version(compiler: String) -> String {
    if compiler == "" { return "not found"; }
    let mut args: Vec<String> = Vec::new();
    args.push("--version");
    let process = std::process::run_timeout(compiler, args, std::env::current_dir(), 10000);
    if !process.ok { return "not found"; }
    process.stdout_str.trim().replace("clack ", "")
}

pub fn clack_version() -> String { compiler_version(find_clack()) }

// GitHub's latest/download/SHA256SUMS names the versioned asset. No API
// request (or baked-in version) is needed. Only accept a plain x.y.z tag.
fn release_version(sums: String) -> String {
    let prefix = "  clack-";
    let start = 64 + prefix.len();
    let suffix = "-macos-arm64.tar.gz";
    for line in std::fs::read_to_string(sums).unwrap_or("").lines() {
        if line.len() <= start + suffix.len() || !line.ends_with(suffix.clone()) || line.slice(64, start) != prefix { continue; }
        let version = line.slice(start, line.len() - suffix.len());
        if crate::update::version_key(version.clone()) >= 0 { return version; }
    }
    ""
}

fn install_clack(work: String, compiler: String, runtime: String) -> String {
    let custom = std::env::var("BEZEL_CLACK_BASE_URL").unwrap_or("");
    let mut version = std::env::var("BEZEL_CLACK_VERSION").unwrap_or("");
    if version.starts_with("v") { version = version.slice(1, version.len()); }
    if version != "" && crate::update::version_key(version.clone()) < 0 { return "invalid BEZEL_CLACK_VERSION (expected x.y.z)"; }
    let releases = "https://github.com/michael-berardi/clack/releases";
    let mut base = releases.clone() + "/latest/download";
    if version != "" { base = releases.clone() + "/download/v" + version.clone(); }
    let mut protocol = "=https";
    if custom != "" {
        base = custom.clone();
        if base.ends_with("/") { base = base.slice(0, base.len() - 1); }
        // Only a loopback fixture can opt out of HTTPS. No redirects there.
        if base.starts_with("http://127.0.0.1:") || base.starts_with("http://localhost:") {
            if base.contains("@") { return "invalid BEZEL_CLACK_BASE_URL"; }
            protocol = "=http";
        }
    }
    let sums = crate::join(work.clone(), "SHA256SUMS");
    let mut cause = crate::update::download(base.clone() + "/SHA256SUMS", sums.clone(), 15, protocol.clone());
    if custom != "" && version != "" && cause.contains("404") {
        base = base + "/v" + version.clone();
        cause = crate::update::download(base.clone() + "/SHA256SUMS", sums.clone(), 15, protocol.clone());
    }
    if cause != "" { return "SHA256SUMS download failed: " + cause; }
    if version == "" {
        version = release_version(sums);
        if version == "" { return "no macOS arm64 Clack release in SHA256SUMS"; }
        if custom == "" { base = releases + "/download/v" + version.clone(); }
    }
    let name = "clack-" + version.clone() + "-macos-arm64.tar.gz";
    let why = crate::update::unpack_release(work.clone(), base + "/", name, protocol.clone());
    if why != "" { return why; }
    let root = crate::join(work, "new/clack-" + version.clone());
    let program = crate::join(root.clone(), "bin/clack");
    let files = crate::join(root, "share/clack/runtime");
    if crate::kind(program.clone()) != 1 || crate::kind(files.clone()) != 2 { return "missing compiler or runtime in Clack release"; }
    if protocol == "=https" {
        let sig = crate::update::verify_signature(program.clone(), false, "clack");
        if sig != "" { return sig; }
    }
    if compiler_version(program.clone()) != version { return "download does not run as Clack " + version; }
    if std::fs::create_dir_all(std::path::parent(compiler.clone())).is_err() || std::fs::create_dir_all(std::path::parent(runtime.clone())).is_err() { return "cannot create Clack install directories"; }
    // Publish the compiler last. Keep any old runtime until both moves succeed.
    if std::fs::is_file(compiler.clone()) { return ""; }
    let old = std::fs::exists(runtime.clone());
    if old {
        if crate::kind(runtime.clone()) != 2 || !crate::update::exchange(files.clone(), runtime.clone()) { return "cannot replace " + runtime; }
    } else if std::fs::rename(files.clone(), runtime.clone()).is_err() { return "cannot install " + runtime; }
    if std::fs::rename(program, compiler.clone()).is_err() {
        if old { crate::update::exchange(files, runtime); } else { std::fs::rename(runtime, files); }
        return "cannot install " + compiler;
    }
    ""
}

// Only the CLI's build and run paths may fetch a missing compiler.
pub fn compiler() -> String {
    let found = find_clack();
    if found != "" { return found; }
    let home = std::env::home_dir();
    let local = crate::join(home.clone(), ".local/bin/clack");
    let mut why = String::new();
    if std::env::var("CLACK").is_some() { why = "CLACK is empty"; }
    else if std::env::var("BEZEL_NO_AUTO_CLACK").unwrap_or("") == "1" { why = "automatic installation disabled by BEZEL_NO_AUTO_CLACK=1"; }
    else if std::env::os() != "macos" || std::env::arch() != "aarch64" { why = format!("automatic installation is unsupported on {} / {} (requires macOS arm64)", std::env::os(), std::env::arch()); }
    else if !home.starts_with("/") { why = "no absolute home directory"; }
    else {
        let work = crate::stage_dir();
        if work == "" { why = "cannot create private staging directory"; }
        else {
            eprintln!("bezel: Clack not found; downloading and verifying Clack for macOS arm64");
            why = install_clack(work.clone(), local.clone(), crate::join(home, ".local/share/clack/runtime"));
            std::fs::remove_dir_all(work);
            if why == "" { return local; }
        }
    }
    crate::fail("Clack not found: " + why + ". Install Clack: https://github.com/michael-berardi/clack/releases/latest");
    ""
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

fn target_os(triple: String) -> String {
    if triple == "" { return std::env::os(); }
    if triple.contains("windows") { return "windows"; }
    if triple.contains("darwin") || triple.contains("apple") { return "macos"; }
    if triple.contains("linux") { return "linux"; }
    std::env::os()
}

fn stage_sources(home: String, tmp: String, os: String) -> bool {
    let mut files: Vec<String> = Vec::new();
    files.push("clack.toml");
    files.push("src/main.cl");
    files.push("src/desktop.cl");
    files.push("platform/bezel_platform.h");
    files.push("platform/bezel_update.h");
    if os == "macos" {
        files.push("platform/macos/bezel_macos.m");
    } else if os == "windows" {
        files.push("platform/windows/bezel_win.c");
        files.push("platform/windows/webview2_shim.h");
        files.push("platform/windows/webview2/WebView2.h");
    } else {
        files.push("platform/linux/bezel_linux.c");
    }
    for file in files {
        let src = crate::join(home.clone(), file.clone());
        let dst = crate::join(tmp.clone(), file);
        if std::fs::create_dir_all(std::path::parent(dst.clone())).is_err() || std::fs::copy(src, dst).is_err() { return false; }
    }
    // Built apps get no updater and none of the code that builds.
    let none = "pub fn command(args: Vec<String>) -> i32 { 1 }\npub fn before() {}\npub fn after(quiet: bool, ok: bool) {}\n";
    let build = "pub fn compiler() -> String { \"\" }\npub fn help() {}\npub fn doctor(json: bool) {}\npub fn scaffold(dir: String) -> i32 { 1 }\npub fn settings(source: String) -> String { source }\npub fn problem(source: String) -> String { source }\n" +
        "pub fn app(root: String, app: crate::App, config: String, manifest: String, target: String, release: bool, plain: bool, source: String, triple: String) -> i32 { 1 }\n";
    if std::fs::write(crate::join(tmp.clone(), "src/update.cl"), none).is_err() || std::fs::write(crate::join(tmp.clone(), "src/build.cl"), build).is_err() ||
       std::fs::write(crate::join(tmp.clone(), "src/bundle.cl"), "// Not in an app.\n").is_err() { return false; }
    std::fs::copy(crate::join(home, "platform/bezel_clack_bridge.c"), crate::join(tmp, "platform/bridge_impl.h")).is_ok()
}

fn copy_sibling_headers(src: String, dst_dir: String) -> String {
    let dir = std::path::parent(src);
    if dir == "" { return ""; }
    let entries = std::fs::read_dir(dir.clone());
    if entries.is_err() { return ""; }
    for name in entries.unwrap() {
        if !name.ends_with(".h") { continue; }
        let header = crate::join(dir.clone(), name.clone());
        if crate::kind(header.clone()) != 1 { continue; }
        if std::fs::copy(header, crate::join(dst_dir.clone(), name.clone())).is_err() {
            return "cannot copy native header: " + name;
        }
    }
    ""
}

// Give each translation unit a private, generated filename inside its own
// directory with sibling headers copied alongside. App paths never enter TOML
// or overwrite the staged SDK, even with matching basenames.
fn stage_c_sources(root: String, tmp: String, paths: Vec<String>, tag: String) -> String {
    let mut units = String::new();
    let mut index: usize = 0;
    for path in paths {
        let mut src = root.clone();
        for part in path.split("/") {
            src = crate::join(src, part);
            if crate::kind(src.clone()) < 1 { return "!missing or unsafe native source: " + path; }
        }
        let ext = if path.ends_with(".m") { "m" } else { "c" };
        let unit_dir_rel = format!("plugin_{}_{}", tag, index);
        let unit_dir = crate::join(tmp.clone(), unit_dir_rel.clone());
        let unit_name = format!("plugin_{}_{}.{}", tag, index, ext);
        let unit_rel = unit_dir_rel + "/" + unit_name.clone();
        if crate::kind(src.clone()) != 1 || std::fs::create_dir_all(unit_dir.clone()).is_err() ||
           std::fs::copy(src.clone(), crate::join(unit_dir.clone(), unit_name)).is_err() {
            return "!cannot copy native source: " + path;
        }
        let h_err = copy_sibling_headers(src, unit_dir);
        if h_err != "" { return "!" + h_err; }
        units.push_str(crate::quote(unit_rel) + ", ");
        index += 1;
    }
    units
}

fn add_os_libs(project: String, key: String, libs: String) -> String {
    if libs == "" { return project; }
    let needle = "\n" + key.clone() + " = [";
    if project.contains(needle.clone()) {
        return project.replace(needle.clone(), needle + libs);
    }
    let trimmed = if libs.ends_with(", ") { libs.slice(0, libs.len() - 2) } else { libs };
    project.replace("\nlink_libs = [", "\n" + key + " = [" + trimmed + "]\nlink_libs = [")
}

fn stage_native(root: String, tmp: String, app: crate::App, release: bool, os: String, win_res: String, win_gui: bool, id: String) -> String {
    if win_gui {
        let program = crate::join(tmp.clone(), "src/main.cl");
        let source = std::fs::read_to_string(program.clone()).unwrap_or("");
        if std::fs::write(program, "#![windows_subsystem = \"windows\"]\n" + source).is_err() {
            return "cannot set Windows GUI subsystem";
        }
    }
    let own = app.sources.len() == 0 && app.macos_sources.len() == 0 && app.linux_sources.len() == 0 && app.win_sources.len() == 0 && app.clack.len() == 0;
    // Only Bezel's own code is compiled for size, never the app's.
    let small = own && release && os == "macos";
    if own && !small && app.frameworks == "" && app.libs == "" && app.macos_libs == "" && app.linux_libs == "" && app.win_libs == "" && app.updates == "" && win_res == "" && id == "" { return ""; }
    let file = crate::join(tmp.clone(), "clack.toml");
    let mut project = std::fs::read_to_string(file.clone()).unwrap_or("");
    if project == "" { return "cannot read SDK clack.toml"; }
    if small { project = project.replace("\nc_flags = [", "\nc_flags = [\"-Oz\", "); }
    if id != "" { project = project.replace("\nc_flags = [", "\nc_flags = [" + crate::quote("-DBEZEL_APP_ID=\"" + id + "\"") + ", "); }
    if app.updates != "" { project = project.replace("\nc_flags = [", "\nc_flags = [\"-DBEZEL_UPDATE_NOTICE=1\", "); }
    if !project.contains("\nc_sources = [") || !project.contains("\nlink_libs = [") ||
       !project.contains("\nc_flags = [") || !project.contains("\nmacos_frameworks = [") {
        return "incompatible Bezel SDK: missing native build settings";
    }
    let mut modules: String = "mod update;\n";
    let has_clack = app.clack.len() > 0;
    if has_clack {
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
    let units = stage_c_sources(root.clone(), tmp.clone(), app.sources, "c");
    if units.starts_with("!") { return units.slice(1, units.len()); }
    let macos_units = stage_c_sources(root.clone(), tmp.clone(), app.macos_sources, "m");
    if macos_units.starts_with("!") { return macos_units.slice(1, macos_units.len()); }
    let linux_units = stage_c_sources(root.clone(), tmp.clone(), app.linux_sources, "l");
    if linux_units.starts_with("!") { return linux_units.slice(1, linux_units.len()); }
    let win_units = stage_c_sources(root, tmp, app.win_sources, "w");
    if win_units.starts_with("!") { return win_units.slice(1, win_units.len()); }

    let has_os_sources =
        (os == "macos" && macos_units != "") ||
        (os == "linux" && linux_units != "") ||
        (os == "windows" && win_units != "");
    if units != "" || has_os_sources {
        project = project.replace("\nc_flags = [", "\nc_flags = [\"-DBEZEL_HAS_APP_PLUGIN=1\", ");
    }
    if units != "" {
        project = project.replace("\nc_sources = [", "\nc_sources = [" + units);
    }
    if macos_units != "" {
        project = project.replace("\nmacos_c_sources = [", "\nmacos_c_sources = [" + macos_units);
    }
    if linux_units != "" {
        project = project.replace("\nlinux_c_sources = [", "\nlinux_c_sources = [" + linux_units);
    }
    if win_units != "" {
        project = project.replace("\nwindows_c_sources = [", "\nwindows_c_sources = [" + win_units);
    }
    project = project.replace("\nmacos_frameworks = [", "\nmacos_frameworks = [" + app.frameworks);
    project = project.replace("\nlink_libs = [", "\nlink_libs = [" + app.libs);
    project = add_os_libs(project, "macos_link_libs", app.macos_libs);
    project = add_os_libs(project, "linux_link_libs", app.linux_libs);
    let mut wlibs = app.win_libs;
    if win_res != "" { wlibs.push_str(crate::quote(win_res) + ", "); }
    project = add_os_libs(project, "windows_link_libs", wlibs);
    if std::fs::write(file, project).is_err() { return "cannot write native clack.toml"; }
    ""
}

fn compile_app(home: String, tmp: String, root: String, app: crate::App, config: String, manifest: String, out: String, release: bool, minimum: String, os: String, triple: String, b: crate::bundle::Bundle, win_gui: bool) -> i32 {
    if !stage_sources(home.clone(), tmp.clone(), os.clone()) { return crate::fail("missing Bezel source SDK; set BEZEL_HOME to the Bezel checkout"); }
    let mut win_res = String::new();
    // macOS reads the bundle id from the bundle.
    let id = if os == "macos" { "" } else { b.identifier.clone() };
    if os == "windows" {
        win_res = crate::bundle::make_win_resources(b, home.clone(), root.clone(), app.name.clone(), app.version.clone(), tmp.clone());
        if win_res.starts_with("!") { return crate::fail(win_res.slice(1, win_res.len())); }
    }
    let error = stage_native(root, tmp.clone(), app, release, os, win_res, win_gui, id);
    if error != "" { return crate::fail(error); }
    let path = crate::join(tmp.clone(), "platform/bezel_clack_bridge.c");
    if unsafe { bezel_write_bundle(path, config, manifest) } != 0 { return crate::fail("cannot write embedded assets"); }
    let mut compiler = compiler();
    if compiler == "" { return 1; }
    let mut argv: Vec<String> = Vec::new();
    if minimum != "" {
        argv.push("MACOSX_DEPLOYMENT_TARGET=" + minimum);
        argv.push(compiler);
        compiler = "/usr/bin/env";
    }
    argv.push("build");
    if triple != "" {
        argv.push("--target");
        argv.push(triple);
    }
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

pub fn app(root: String, app: crate::App, config: String, manifest: String, target: String, release: bool, plain: bool, source: String, triple: String) -> i32 {
    let os = target_os(triple.clone());
    let mut b = crate::bundle::read(source);
    let can_bundle = os == "macos" || os == "linux" || os == "windows";
    if b.wanted && !can_bundle && !plain { eprintln!("bezel: [bundle] is supported on macOS, Linux and Windows; building the program"); }
    if plain || !can_bundle { b.wanted = false; }
    let suffix = if os == "linux" { ".AppImage" } else if os == "windows" { ".exe" } else { ".app" };
    let mut out = target;
    if out == "" {
        if b.wanted && os == "windows" { out = app.name.clone() + "-" + app.version.clone() + "-setup.exe"; }
        else if b.wanted { out = app.name.clone() + suffix.clone(); }
        else if os == "windows" { out = "bezel-app.exe"; }
        else { out = "bezel-app"; }
    }
    b.agent = !app.dock;
    b.arch = if triple == "" { std::env::arch() } else if triple.starts_with("arm64") { "aarch64" } else { triple.split("-").next().unwrap_or("") };
    if b.wanted {
        let why = if os == "windows" { crate::bundle::problem_windows(b.clone(), root.clone(), app.name.clone(), app.version.clone()) }
            else { crate::bundle::problem(b.clone(), root.clone(), app.name.clone(), app.version.clone(), app.media) };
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
    if b.wanted && os != "windows" {
        let program = crate::join(tmp.clone(), "program");
        let min = if os == "macos" { b.minimum.clone() } else { "" };
        code = compile_app(sdk.clone(), tmp.clone(), root.clone(), app.clone(), config, manifest, program.clone(), release, min, os, triple, b.clone(), false);
        if code == 0 { code = build_bundle(root, sdk, app, tmp.clone(), out.clone(), b, program); }
    } else if b.wanted && os == "windows" {
        let program = crate::join(tmp.clone(), "program.exe");
        code = compile_app(sdk.clone(), tmp.clone(), root.clone(), app.clone(), config, manifest, program.clone(), release, "", os, triple, b.clone(), true);
        if code == 0 {
            let work = crate::join(tmp.clone(), "bundle");
            if std::fs::create_dir_all(work.clone()).is_err() {
                code = crate::fail("cannot create private staging directory");
            } else {
                let why = crate::bundle::assemble_windows(b, sdk, root, app.name, app.version, program, work, out.clone());
                if why != "" { code = crate::fail(why); }
            }
        }
    } else {
        code = compile_app(sdk, tmp.clone(), root, app, config, manifest, out.clone(), release, "", os, triple, b, false);
    }
    std::fs::remove_dir_all(tmp);
    if code == 0 { println!("Built {}", out); }
    code
}

// bezel.toml without what only `bezel build` reads, and the check of that part.
pub fn settings(source: String) -> String { crate::bundle::without(source) }
pub fn problem(source: String) -> String { crate::bundle::read(source).error }
