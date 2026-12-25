// SPDX-License-Identifier: Apache-2.0
// `bezel build` on macOS: the .app that [bundle] in bezel.toml asks for. The
// apps it makes get an empty copy of this module.
#[axiom] extern "C" fn bezel_program_kind(path: String) -> i64;

pub struct Bundle {
    wanted: bool, identifier: String, executable: String, icon: String, category: String,
    copyright: String, minimum: String, number: String, plist: String, entitlements: String,
    helpers: Vec<String>, sources: Vec<String>, targets: Vec<String>,
    programs: Vec<String>, grants: Vec<String>, windows_icon: String, windows_helpers: Vec<String>, publisher: String, agent: bool, error: String
}

fn header(line: String) -> bool { line.starts_with("[") && line.ends_with("]") && !line.contains("=") }
fn ours(line: String) -> bool { line == "[bundle]" || line == "[bundle.resources]" || line == "[bundle.entitlements]" }

// The settings an app itself needs: all but the ones for this module.
pub fn without(source: String) -> String {
    let mut out = String::new();
    let mut skip = false;
    for raw in source.lines() {
        let line = crate::strip_comment(raw.clone());
        if header(line.clone()) { skip = ours(line); }
        if !skip { out.push_str(raw + "\n"); }
    }
    out
}

fn digits(version: String, most: usize) -> bool {
    let parts = version.split(".");
    if parts.len() > most { return false; }
    for part in parts {
        let n = part.parse_i64().unwrap_or(-1);
        if n < 0 || format!("{}", n) != part { return false; }
    }
    true
}
fn identifier(id: String) -> bool {
    if !id.contains(".") || id.len() > 155 || !crate::valid_name(id.clone(), ".") || id.contains("_") { return false; }
    for part in id.split(".") { if part == "" { return false; } }
    true
}

pub fn read(source: String) -> Bundle {
    let mut b = Bundle { wanted: false, identifier: "", executable: "", icon: "", category: "", copyright: "",
        minimum: "14.0", number: "", plist: "", entitlements: "", helpers: Vec::new(), sources: Vec::new(),
        targets: Vec::new(), programs: Vec::new(), grants: Vec::new(), windows_icon: "", windows_helpers: Vec::new(), publisher: "", agent: false, error: "" };
    let mut section = String::new();
    let mut pending = String::new();
    let mut seen: String = "\n";
    for entry in source.lines() {
        let line = pending.clone() + crate::strip_comment(entry);
        if line == "" { continue; }
        if pending == "" && header(line.clone()) {
            section = line.clone();
            if !ours(line.clone()) { continue; }
            b.wanted = true;
            if seen.contains("\n" + line + "\n") { b.error = "duplicate section: " + line; return b; }
            seen.push_str(line + "\n");
            continue;
        }
        if !ours(section.clone()) { continue; }
        // A quoted key may hold any character, "=" too.
        let mut sep: i64 = -1;
        if line.starts_with("\"") {
            let mut q: usize = 1;
            let mut esc = false;
            while q < line.len() {
                let ch = line.slice(q, q + 1);
                if esc { esc = false; }
                else if ch == "\\" { esc = true; }
                else if ch == "\"" { break; }
                q += 1;
            }
            if q < line.len() {
                let after = line.slice(q + 1, line.len());
                let eq = after.find("=");
                if eq >= 0 && after.slice(0, eq as usize).trim() == "" { sep = (q + 1) as i64 + eq; }
            }
        } else {
            sep = line.find("=");
        }
        if sep < 1 { b.error = "expected key = value in " + section; return b; }
        let mut key = line.slice(0, sep as usize).trim();
        let mut raw = line.slice((sep + 1) as usize, line.len()).trim();
        if raw.starts_with("[") && !raw.ends_with("]") { pending = line; continue; }
        pending = "";
        if raw.ends_with("]") {
            let body = raw.slice(0, raw.len() - 1).trim();
            if body.ends_with(",") { raw = body.slice(0, body.len() - 1) + "]"; }
        }
        if key.starts_with("\"") { key = key.slice(1, key.len() - 1); }
        let field = section.clone() + key.clone();
        if seen.contains("\n" + field.clone() + "\n") { b.error = "duplicate field: " + key; return b; }
        seen.push_str(field + "\n");
        let parsed = std::json::parse(raw.clone());
        if parsed.is_err() || raw.contains("\\u00") { b.error = "invalid value for " + key; return b; }
        let v = parsed.unwrap();
        if section == "[bundle]" && (key == "helpers" || key == "windows_helpers") {
            if !v.is_array() { b.error = "expected string array: " + key; return b; }
            let mut i: usize = 0;
            while i < v.len() {
                let path = crate::relative(v.at(i).unwrap().as_str().unwrap_or(""));
                if path == "" { b.error = key + " are files in the app's folder"; return b; }
                if key == "windows_helpers" { b.windows_helpers.push(path); } else { b.helpers.push(path); }
                i += 1;
            }
            continue;
        }
        let text = v.as_str().unwrap_or("");
        if text == "" { b.error = "expected nonempty string: " + key; return b; }
        if section != "[bundle]" {
            let path = crate::relative(key.clone());
            let other = crate::relative(text.clone());
            if path == "" || other == "" { b.error = "expected two relative paths without \"..\": " + key; return b; }
            if section == "[bundle.resources]" { b.sources.push(path); b.targets.push(other); }
            else { b.programs.push(path); b.grants.push(other); }
            continue;
        }
        if key == "identifier" { b.identifier = text; }
        else if key == "executable" { b.executable = text; }
        else if key == "copyright" { b.copyright = text; }
        else if key == "publisher" { b.publisher = text; }
        else if key == "category" { b.category = text.replace("public.app-category.", ""); }
        else if key == "minimum_macos" { b.minimum = text; }
        else if key == "build" { b.number = text; }
        else if key == "icon" || key == "windows_icon" || key == "info_plist" || key == "entitlements" {
            let path = crate::relative(text.clone());
            if path == "" { b.error = "not a file in the app's folder: " + text; return b; }
            if key == "icon" { b.icon = path.clone(); }
            if key == "windows_icon" { b.windows_icon = path.clone(); }
            if key == "info_plist" { b.plist = path.clone(); }
            if key == "entitlements" { b.entitlements = path; }
        } else { b.error = "unknown field: [bundle]" + key; return b; }
    }
    if !b.wanted { return b; }
    if pending != "" { b.error = "incomplete list in [bundle]"; }
    else if !identifier(b.identifier.clone()) { b.error = "[bundle] identifier is letters, digits, \"-\" and dots, as in com.example.app"; }
    else if b.executable != "" && (b.executable.starts_with(".") || !crate::valid_name(b.executable.clone(), " .")) { b.error = "invalid executable name"; }
    else if b.category != "" && (!crate::valid_name(b.category.clone(), "") || b.category.contains("_")) { b.error = "category is like \"developer-tools\""; }
    else if !digits(b.minimum.clone(), 3) || b.minimum.split(".")[0].parse_i64().unwrap_or(0) < 11 { b.error = "minimum_macos is a version, 11.0 or later"; }
    else if b.number != "" && !digits(b.number.clone(), 3) { b.error = "build is one to three numbers with dots"; }
    else if b.icon != "" && !b.icon.ends_with(".icns") && !b.icon.ends_with(".png") && !b.icon.ends_with(".ico") { b.error = "icon is an .icns, .ico or .png file"; }
    else if b.windows_icon != "" && !b.windows_icon.ends_with(".ico") && !b.windows_icon.ends_with(".png") { b.error = "windows_icon is an .ico or .png file"; }
    b
}

// Runs one tool. "" when it worked, or what it said. A message never names the
// signing identity, which holds a person's name.
fn tool(program: String, args: Vec<String>, hide: String) -> String {
    let done = std::process::run(program.clone(), args, "/");
    if done.ok { return ""; }
    let mut why = (done.stderr_str + done.stdout_str).trim();
    if hide != "" && hide != "-" {
        // This one lists every certificate that matches, by name.
        if why.contains("ambiguous") { why = "the identity fits more than one certificate; give the SHA-1 of one"; }
        why = why.replace(hide, "<identity>");
    }
    std::path::file_name(program) + ": " + if why == "" { "failed" } else { why }
}
fn list(a: String, b: String) -> Vec<String> { let mut v: Vec<String> = Vec::new(); v.push(a); v.push(b); v }

// A regular file inside the app's folder, no link anywhere on the way.
fn inside(root: String, path: String) -> String {
    let mut full = root;
    for part in path.split("/") {
        full = crate::join(full, part);
        if crate::kind(full.clone()) < 1 { return ""; }
    }
    full
}

fn copy(from: String, to: String) -> String {
    let mut args: Vec<String> = Vec::new();
    args.push("--norsrc"); args.push("--noextattr"); args.push("--noacl"); args.push("--noqtn");
    args.push(from); args.push(to);
    tool("/usr/bin/ditto", args, "")
}

fn xml(s: String) -> String { s.replace("&", "&amp;").replace("<", "&lt;").replace(">", "&gt;") }
fn entry(key: String, value: String) -> String { "  <key>" + key + "</key>\n  <string>" + xml(value) + "</string>\n" }

fn has(plist: String, key: String) -> bool {
    let mut args: Vec<String> = Vec::new();
    args.push("-extract"); args.push(key.replace(".", "\\.")); args.push("raw"); args.push("-o"); args.push("-"); args.push(plist);
    tool("/usr/bin/plutil", args, "") == ""
}
fn plist_problem(root: String, path: String) -> String {
    let file = inside(root, path.clone());
    if file == "" || crate::kind(file.clone()) != 1 { return "missing or unsafe file: " + path; }
    let mut args: Vec<String> = Vec::new();
    args.push("-lint"); args.push("-s"); args.push(file);
    if tool("/usr/bin/plutil", args, "") != "" { return "not a property list: " + path; }
    ""
}

// Everything that can be refused before the compiler runs.
pub fn problem(b: Bundle, root: String, name: String, version: String, media: i64) -> String {
    if name.contains("/") || name.contains(":") || name.starts_with(".") || name.contains("\n") || name.len() > 200 { return "[app] name cannot name a bundle"; }
    if !digits(version, 3) && b.number == "" { return "[app] version is not one to three numbers, so set build in [bundle]"; }
    let mut files: Vec<String> = Vec::new();
    if b.icon != "" {
        if b.icon.ends_with(".ico") { return "icon on macOS must be .icns or .png"; }
        files.push(b.icon.clone());
    }
    for path in b.helpers.clone() { files.push(path); }
    for path in b.sources.clone() { files.push(path); }
    for path in files { if inside(root.clone(), path.clone()) == "" { return "missing or unsafe file: " + path; } }
    for path in b.helpers.clone() {
        if unsafe { bezel_program_kind(inside(root.clone(), path.clone())) } != 1 { return "helpers are compiled programs; put scripts in [bundle.resources]: " + path; }
    }
    if b.plist != "" {
        let why = plist_problem(root.clone(), b.plist.clone());
        if why != "" { return why; }
        for key in "CFBundleIdentifier CFBundleExecutable CFBundleName CFBundleVersion CFBundleShortVersionString CFBundlePackageType CFBundleIconFile LSMinimumSystemVersion LSApplicationCategoryType NSHumanReadableCopyright".split(" ") {
            if has(inside(root.clone(), b.plist.clone()), key.clone()) { return key + " comes from bezel.toml; take it out of " + b.plist; }
        }
    }
    let mut grants = b.grants.clone();
    if b.entitlements != "" { grants.push(b.entitlements.clone()); }
    for path in grants {
        let why = plist_problem(root.clone(), path);
        if why != "" { return why; }
    }
    // Without these macOS ends the app, or refuses without a question.
    let mut bit: i64 = 1;
    for need in "NSCameraUsageDescription com.apple.security.device.camera\nNSMicrophoneUsageDescription com.apple.security.device.audio-input".lines() {
        let words = need.split(" ");
        if (media & bit) != 0 {
            if b.plist == "" || !has(inside(root.clone(), b.plist.clone()), words[0].clone()) { return "[security] media needs " + words[0] + " in the info_plist file"; }
            if b.entitlements == "" || !has(inside(root.clone(), b.entitlements.clone()), words[1].clone()) { return "[security] media needs " + words[1] + " in the entitlements file"; }
        }
        bit = bit * 2;
    }
    ""
}

fn make_icon(from: String, work: String, to: String) -> String {
    if from.ends_with(".icns") { return copy(from, to); }
    let set = crate::join(work, "icon.iconset");
    if std::fs::create_dir_all(set.clone()).is_err() { return "cannot write the icon"; }
    for spec in "16 16x16\n32 16x16@2x\n32 32x32\n64 32x32@2x\n128 128x128\n256 128x128@2x\n256 256x256\n512 256x256@2x\n512 512x512\n1024 512x512@2x".lines() {
        let words = spec.split(" ");
        let mut args: Vec<String> = Vec::new();
        args.push("-z"); args.push(words[0].clone()); args.push(words[0].clone()); args.push(from.clone());
        args.push("--out"); args.push(crate::join(set.clone(), "icon_" + words[1] + ".png"));
        let why = tool("/usr/bin/sips", args, "");
        if why != "" { return why; }
    }
    let mut args: Vec<String> = Vec::new();
    args.push("-c"); args.push("icns"); args.push("-o"); args.push(to); args.push(set);
    tool("/usr/bin/iconutil", args, "")
}

fn info(b: Bundle, name: String, version: String, program: String) -> String {
    let mut out: String = "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" \"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n<plist version=\"1.0\">\n<dict>\n";
    let number = if b.number == "" { version.clone() } else { b.number.clone() };
    out.push_str(entry("CFBundleInfoDictionaryVersion", "6.0") + entry("CFBundlePackageType", "APPL"));
    out.push_str(entry("CFBundleName", name) + entry("CFBundleExecutable", program));
    out.push_str(entry("CFBundleIdentifier", b.identifier) + entry("CFBundleShortVersionString", version) + entry("CFBundleVersion", number));
    out.push_str(entry("LSMinimumSystemVersion", b.minimum));
    if b.icon != "" { out.push_str(entry("CFBundleIconFile", "AppIcon")); }
    if b.category != "" { out.push_str(entry("LSApplicationCategoryType", "public.app-category." + b.category)); }
    if b.copyright != "" { out.push_str(entry("NSHumanReadableCopyright", b.copyright)); }
    // no Dock icon from the first moment of a launch
    if b.agent { out.push_str("  <key>LSUIElement</key>\n  <true/>\n"); }
    out + "  <key>NSHighResolutionCapable</key>\n  <true/>\n</dict>\n</plist>\n"
}

// Defaults that the app's own file may change, then that file.
fn finish_info(file: String, extra: String, work: String) -> String {
    if extra != "" {
        let copied = crate::join(work.clone(), "extra.plist");
        let mut args: Vec<String> = Vec::new();
        args.push("-convert"); args.push("xml1"); args.push("-o"); args.push(copied.clone()); args.push(extra);
        let why = tool("/usr/bin/plutil", args, "");
        if why != "" { return why; }
        // PlistBuddy splits its command at spaces; neither path has any.
        let mut merge = list("-c", "Merge " + copied);
        merge.push(file.clone());
        let problem = tool("/usr/libexec/PlistBuddy", merge, "");
        if problem != "" { return problem; }
    }
    for pair in "CFBundleDevelopmentRegion en\nNSPrincipalClass NSApplication".lines() {
        let words = pair.split(" ");
        if has(file.clone(), words[0].clone()) { continue; }
        let mut args: Vec<String> = Vec::new();
        args.push("-insert"); args.push(words[0].clone()); args.push("-string"); args.push(words[1].clone()); args.push(file.clone());
        let why = tool("/usr/bin/plutil", args, "");
        if why != "" { return why; }
    }
    ""
}

struct Signer { identity: String, prefix: String, contents: String, skip: String, programs: Vec<String>, files: Vec<String> }

fn sign(s: Signer, path: String, id: String, grants: String) -> String {
    let mut args: Vec<String> = Vec::new();
    args.push("--force"); args.push("--options"); args.push("runtime");
    args.push(if s.identity == "-" { "--timestamp=none" } else { "--timestamp" });
    if id != "" { args.push("--identifier"); args.push(id); }
    // A program that came signed keeps what its maker said it needs.
    if grants != "" { args.push("--entitlements"); args.push(grants); } else { args.push("--preserve-metadata=entitlements"); }
    args.push("--sign"); args.push(s.identity.clone()); args.push(path.clone());
    let why = tool("/usr/bin/codesign", args, s.identity.clone());
    if why == "" { return ""; }
    "cannot sign " + path.slice(s.contents.len() + 1, path.len()) + ": " + why
}

fn code_folder(path: String, name: String) -> bool {
    for ending in ".app .framework .xpc .appex .bundle .plugin".split(" ") {
        if name.ends_with(ending) {
            for at in "Contents/Info.plist Resources/Info.plist Info.plist".split(" ") { if std::fs::exists(crate::join(path.clone(), at)) { return true; } }
        }
    }
    false
}

// Signs what is inside a folder before the folder: a signature seals the ones
// below it. Refuses a link that leaves the bundle, which would break it later.
fn sign_tree(s: Signer, dir: String) -> String {
    for name in std::fs::read_dir(dir.clone()).unwrap() {
        let path = crate::join(dir.clone(), name.clone());
        let short = path.slice(s.contents.len() + 1, path.len());
        let kind = crate::kind(path.clone());
        if kind == 2 {
            let why = sign_tree(s.clone(), path.clone());
            if why != "" { return why; }
        } else if kind != 1 {
            if !std::fs::canonicalize(path.clone()).starts_with(s.contents.clone() + "/") { return "a link to something outside the bundle, or to nothing: " + short; }
            continue;
        }
        let folder = kind == 2 && code_folder(path.clone(), name.clone());
        if !folder && (kind == 2 || short == s.skip || unsafe { bezel_program_kind(path.clone()) } < 1) { continue; }
        let mut grants = String::new();
        let mut i: usize = 0;
        while i < s.programs.len() { if s.programs[i] == short { grants = s.files[i].clone(); } i += 1; }
        let mut id = String::new();
        if !folder { id = s.prefix.clone() + "." + name; }
        let why = sign(s.clone(), path, id, grants);
        if why != "" { return why; }
    }
    ""
}

// Puts the finished program and its files together in `work`. "" or the cause.
pub fn assemble(b: Bundle, root: String, name: String, version: String, program: String, work: String, app: String) -> String {
    let contents = crate::join(app.clone(), "Contents");
    let programs = crate::join(contents.clone(), "MacOS");
    let resources = crate::join(contents.clone(), "Resources");
    let main = if b.executable == "" { name.clone() } else { b.executable.clone() };
    if std::fs::create_dir_all(programs.clone()).is_err() || std::fs::create_dir_all(resources.clone()).is_err() { return "cannot create the bundle"; }
    if std::fs::rename(program, crate::join(programs.clone(), main.clone())).is_err() { return "cannot move the program into the bundle"; }
    for path in b.helpers.clone() {
        let to = crate::join(programs.clone(), std::path::file_name(path.clone()));
        if std::fs::exists(to.clone()) { return "two programs with one name: " + path; }
        let why = copy(inside(root.clone(), path), to);
        if why != "" { return why; }
    }
    let mut i: usize = 0;
    while i < b.sources.len() {
        let from = inside(root.clone(), b.sources[i].clone());
        let to = crate::join(resources.clone(), b.targets[i].clone());
        if std::fs::exists(to.clone()) && (crate::kind(from.clone()) == 1 || crate::kind(to.clone()) == 1) { return "two resources with one name: " + b.targets[i].clone(); }
        if std::fs::create_dir_all(std::path::parent(to.clone())).is_err() { return "cannot create a folder for " + b.targets[i].clone(); }
        let why = copy(from, to);
        if why != "" { return why; }
        i += 1;
    }
    if b.icon != "" {
        let to = crate::join(resources.clone(), "AppIcon.icns");
        if std::fs::exists(to.clone()) { return "two resources with one name: AppIcon.icns"; }
        let why = make_icon(inside(root.clone(), b.icon.clone()), work.clone(), to);
        if why != "" { return why; }
    }
    let plist = crate::join(contents.clone(), "Info.plist");
    if std::fs::write(plist.clone(), info(b.clone(), name, version, main.clone())).is_err() || std::fs::write(crate::join(contents.clone(), "PkgInfo"), "APPL????").is_err() { return "cannot write Info.plist"; }
    let mut extra = String::new();
    if b.plist != "" { extra = inside(root.clone(), b.plist.clone()); }
    let wrong = finish_info(plist, extra, work);
    if wrong != "" { return wrong; }
    // Every user of the Mac must be able to read what one of them installs.
    let mut modes = list("-R", "u+rwX,go+rX,go-w");
    modes.push(app.clone());
    let refused = tool("/bin/chmod", modes, "");
    if refused != "" { return refused; }

    // Finder data makes codesign refuse the app, and ditto lets some through.
    let cleaned = tool("/usr/bin/xattr", list("-crs", app.clone()), "");
    if cleaned != "" { return cleaned; }

    let real = std::fs::canonicalize(contents);
    let mut identity = std::env::var("BEZEL_SIGN_IDENTITY").unwrap_or("");
    if identity == "" { identity = "-"; }
    let mut files: Vec<String> = Vec::new();
    for path in b.grants.clone() { files.push(inside(root.clone(), path)); }
    for path in b.programs.clone() {
        let full = crate::join(real.clone(), path.clone());
        if !code_folder(full.clone(), path.clone()) && unsafe { bezel_program_kind(full) } < 1 { return "[bundle.entitlements] names no program: " + path; }
        if path == "MacOS/" + main { return "the app's own entitlements go in [bundle] entitlements"; }
    }
    let s = Signer { identity: identity.clone(), prefix: b.identifier.clone(), contents: real.clone(), skip: "MacOS/" + main, programs: b.programs.clone(), files: files };
    let unsigned = sign_tree(s.clone(), real);
    if unsigned != "" { return unsigned; }
    let mut own = String::new();
    if b.entitlements != "" { own = inside(root, b.entitlements.clone()); }
    let mut args: Vec<String> = Vec::new();
    args.push("--force"); args.push("--options"); args.push("runtime");
    args.push(if identity == "-" { "--timestamp=none" } else { "--timestamp" });
    if own != "" { args.push("--entitlements"); args.push(own); }
    args.push("--sign"); args.push(identity.clone()); args.push(app.clone());
    let why = tool("/usr/bin/codesign", args, identity.clone());
    if why != "" { return "cannot sign the app: " + why; }
    let mut check: Vec<String> = Vec::new();
    check.push("--verify"); check.push("--strict"); check.push("--deep"); check.push(app);
    tool("/usr/bin/codesign", check, identity)
}

// Moves the finished app into place. An older one goes back if that fails.
pub fn install(app: String, out: String, work: String) -> String {
    let old = crate::join(work, "old.app");
    let replace = crate::kind(out.clone()) > 0 || std::fs::is_symlink(out.clone());
    if replace {
        if crate::kind(out.clone()) != 2 || !std::fs::exists(crate::join(out.clone(), "Contents/Info.plist")) { return "will not replace " + out + ": it is not an app"; }
        let why = tool("/bin/mv", list(out.clone(), old.clone()), "");
        if why != "" { return why; }
    }
    let why = tool("/bin/mv", list(app, out.clone()), "");
    if why != "" && replace { tool("/bin/mv", list(old, out), ""); }
    why
}


// ---- Windows resources (.rc / manifest / .ico) and NSIS setup.exe --------

fn win_icon_src(b: Bundle, root: String) -> String {
    let rel = if b.windows_icon != "" { b.windows_icon } else if b.icon != "" && !b.icon.ends_with(".icns") { b.icon } else { "" };
    if rel == "" { "" } else { inside(root, rel) }
}

pub fn problem_windows(b: Bundle, root: String, name: String, version: String) -> String {
    if name.contains("/") || name.contains("\\") || name.contains(":") || name.starts_with(".") || name.contains("\n") || name.len() > 200 { return "[app] name cannot name a Windows installer"; }
    if version == "" { return "[app] version is empty"; }
    let rel = if b.windows_icon != "" { b.windows_icon.clone() } else if b.icon != "" && !b.icon.ends_with(".icns") { b.icon.clone() } else { "" };
    if rel != "" && inside(root.clone(), rel.clone()) == "" { return "missing or unsafe file: " + rel; }
    for path in b.windows_helpers.clone() { if inside(root.clone(), path.clone()) == "" { return "missing or unsafe file: " + path; } }
    for path in b.sources.clone() { if inside(root.clone(), path.clone()) == "" { return "missing or unsafe file: " + path; } }
    ""
}

pub fn make_win_resources(b: Bundle, sdk: String, root: String, name: String, version: String, tmp: String) -> String {
    let mut args = list(crate::join(sdk.clone(), "platform/windows/bundle.sh"), "res");
    args.push(sdk); args.push(tmp); args.push(name); args.push(version);
    args.push(b.identifier.clone()); args.push(b.executable.clone());
    args.push(b.copyright.clone()); args.push(b.publisher.clone());
    args.push(win_icon_src(b, root));
    let why = tool("/bin/sh", args, "");
    if why != "" { return "!" + why; }
    "build/app.res.o"
}

pub fn assemble_windows(b: Bundle, sdk: String, root: String, name: String, version: String, program: String, work: String, out: String) -> String {
    let mut helpers = String::new();
    for path in b.windows_helpers.clone() { helpers.push_str(inside(root.clone(), path) + "\n"); }
    let mut res = String::new();
    let mut i: usize = 0;
    while i < b.sources.len() {
        res.push_str(inside(root.clone(), b.sources[i].clone()) + "\t" + b.targets[i].clone() + "\n");
        i += 1;
    }
    let mut args = list(crate::join(sdk.clone(), "platform/windows/bundle.sh"), "nsis");
    args.push(sdk); args.push(work); args.push(out); args.push(program);
    args.push(name); args.push(version); args.push(b.identifier.clone());
    args.push(b.executable.clone()); args.push(b.publisher.clone());
    args.push(win_icon_src(b, root)); args.push(helpers); args.push(res);
    tool("/bin/sh", args, "")
}

#[test]
fn bundle_settings() {
    let base: String = "[app]\nname=\"x\"\n[bundle]\nidentifier=\"com.example.x\"\n";
    let plain = read("[app]\nname=\"x\"\n");
    assert!(!plain.wanted && plain.error == "");
    let b = read(base.clone() + "helpers=[\n \"bin/tool\",\n]\nminimum_macos=\"13.0\"\n[bundle.resources]\n\"a=b/\" = \"c/\"\n[bundle.entitlements]\n\"Resources/c/node\" = \"node.plist\"\n[menu]\nitems=[]");
    assert_eq!(b.error, "");
    assert_eq!(b.helpers[0], "bin/tool");
    assert_eq!(b.sources[0], "a=b");
    assert_eq!(b.targets[0], "c");
    assert_eq!(b.programs[0], "Resources/c/node");
    assert_eq!(without(base.clone() + "[menu]\nitems=[]"), "[app]\nname=\"x\"\n[menu]\nitems=[]\n");
    assert!(read("[bundle]\nidentifier=\"nodots\"").error != "");
    assert!(read("[bundle.resources]\n\"a\"=\"b\"").error != "");
    assert!(read(base.clone() + "identifier=\"com.example.y\"").error != "");
    assert!(read(base.clone() + "minimum_macos=\"10.15\"").error != "");
    assert!(read(base.clone() + "icon=\"../icon.png\"").error != "");
    assert!(read(base.clone() + "secret=\"x\"").error != "");
    assert!(read(base + "[bundle.resources]\n\"a\" = \"../b\"").error != "");
}
