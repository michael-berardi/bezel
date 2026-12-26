# Bezel

Bezel turns a web page and a little code in [Clack](https://github.com/michael-berardi/clack), a small programming language, into a small, fast app for Mac, Linux and Windows.

[Website](https://paretocybernetics.com/projects/bezel/) · [Guide](docs/guide.md) · [Releases](https://github.com/michael-berardi/bezel/releases) · [Changelog](CHANGELOG.md)

Your app uses the web view that is already part of the system, so there is no browser to ship with it. The starter app is one program of about 370 KB. Its first build takes seconds instead of minutes, and its window is on screen in a little more than half the time of the same app in Tauri 2. [Good Night](https://github.com/michael-berardi/goodnight) and [Skribi](https://github.com/michael-berardi/skribi) are built with Bezel.

## Compared with Tauri 2

Both apps show the same page and were built from their official starters on the same Mac.

| | Bezel 0.7.0 | Tauri 2.13.1 |
|---|---:|---:|
| Window on screen | 113 ms | 202 ms |
| First text on the page | 290 ms | 279 ms |
| First build | 1.5 s | 65 s |
| Build after a change | 1.6 s | 45.3 s |
| Program size | 371 KB | 4.0 MB |
| Build files left in the project | none | 990 MB |
| Memory just after the start | 87.2 MB | 81.0 MB |

Measured on one Apple silicon Mac on December 25, 2026. Bezel opens the window first, in the color of your page, and the text follows. The small difference in first text is within the noise. Memory is measured three seconds after the start; after ten, both use about 80 MB. [Method and every sample](docs/guide.md#measured-benchmarks-bezel-vs-tauri-2-apple-silicon-arm64)

## Install

You need a Mac with Apple's Command Line Tools and [Clack](https://github.com/michael-berardi/clack) 0.10.0 or newer, with `~/.local/bin` on your PATH.

```sh
git clone https://github.com/michael-berardi/bezel.git
cd bezel
make install PREFIX="$HOME/.local"
```

Apps for Linux (GTK 3 and WebKitGTK) are AppImages, those for Windows 10 and 11 (WebView2) have a setup program. [Other ways to install](docs/guide.md#quick-start)

## First app

```sh
bezel new myapp
bezel run myapp
bezel build --release -o myapp_bin myapp
```

The first command makes a folder with a web page and a settings file. The second opens it in a window. The third makes the finished program.

## What it does

- **You decide what a page can do.** Bezel's commands for files, the clipboard and dialogs are off until you list them in the settings file. [Permissions](docs/guide.md#example-bezeltoml)
- **Keeps everything inside.** Your page is stored in the program itself. Bezel opens no local web server.
- **Makes a real app.** A few lines in the settings file give you a signed `.app` for the Mac, an AppImage for Linux or a setup program for Windows, with your icon and files. [App bundles](docs/bundle.md)
- **Runs without a window.** Scripts and coding agents can open the app in the background, run a line of JavaScript and save a screenshot.
- **Can tell your users about a new version.** Two lines in the settings file add a daily check and a line with a link to the release. [Update notice](docs/updates.md#a-notice-in-your-app)
- **Has a safe copy for testing.** The mirror is a hidden copy of your app that blocks commands that change files or the clipboard. Try new styles or code there first. [Mirror](docs/guide.md#mirror-a-disposable-effect-denied-twin)

Try the hidden copy on your new app:

```sh
bezel mirror myapp --screenshot /tmp/myapp.png
```

## Good to know

The mirror is not a sandbox, and native code you add to your app can still make changes. Use it with code you trust. [Security](SECURITY.md)

## Privacy

- Bezel has no telemetry. It adds no network connection to an app you build unless you switch on the daily [update notice](docs/updates.md#a-notice-in-your-app).
- In a terminal, the `bezel` command checks for a new version at most once a day. Run `bezel update --notify off` to stop it.
- [PRIVACY.md](PRIVACY.md) has the details.

## License

[Apache 2.0](LICENSE). See [NOTICE](NOTICE) and [Contributing](CONTRIBUTING.md). Bezel is part of [Pareto Cybernetics](https://paretocybernetics.com/projects/bezel/).
