<!-- update-contract: v1 -->
# Updates

The `bezel` command tells you when a newer release exists and installs it with
one command. Automatic installs stay off until you turn them on.

**Apps you build with Bezel do not contain the updater.** It is only in the
`bezel` command. An app can ask for a [notice](#a-notice-in-your-app) that
tells its users about a new release; it downloads and installs nothing.

## The daily check

After a command finishes in a terminal, `bezel` may start a small background
helper. At most once a day it makes one anonymous request for the public
release record:

```text
https://api.github.com/repos/michael-berardi/bezel/releases/latest
```

It sends the fixed User-Agent `bezel-update-check` and no version, identifier,
cookie or machine data. Your command never waits for it. The check gives up
after 4 seconds. A failure is recorded with its cause, and the next automatic
check is a day later. Only stable `x.y.z` releases newer than yours count.

There is no automatic check and no notice when:

- stdout or stderr is not a terminal
- the command is `mirror`, `ipc-call` or `update`, or uses `--headless`, `--mirror` or `--json`
- `CI`, `CLAUDECODE`, `CODEX_SANDBOX`, `GEMINI_CLI` or `AI_AGENT` is set
- `BEZEL_NO_UPDATE_CHECK` is set
- you ran `bezel update --notify off`

## The notice

It goes to stderr after your command, at most once a day for each version:

```text
bezel 0.6.0 available (you have 0.5.0) · run: bezel update
turn on automatic updates: bezel update --auto on · skip: bezel update --skip
```

The second line offers automatic updates only where they work.

## Commands

| Command | What it does |
| --- | --- |
| `bezel update` | Check now, show the notes, ask, install. Without a terminal it installs without asking. |
| `bezel update --check` | Report only. Exit code 0: up to date. 10: update available. 1: the check failed, with the cause. |
| `bezel update --skip` | Hide the version the notice named. A newer one shows again. |
| `bezel update --rollback` | Go back to the version you last updated from. |
| `bezel update --auto on\|off\|status` | Automatic installs. Off by default. Turning them on also turns the daily check on. |
| `bezel update --notify on\|off\|status` | The daily check and notice. On by default. Turning them off also turns automatic installs off, so Bezel checks for its own updates only when you run `bezel update`. [Clack installation](guide.md#quick-start) has a separate switch. |

With automatic installs on, the background helper installs a new release and
your next command runs it. Each version is tried once. If that fails, your
version stays, `bezel update --auto status` shows the cause, and the notice
comes back.

## Which copies can update themselves

Copies installed with `make install` on an Apple Silicon Mac. There, Bezel has a
folder of its own (`share/bezel`) and can replace it safely.

For every other copy, `bezel update` changes nothing and tells you what to do:

- **The download, unpacked by hand.** Its folder may hold your own files.
- **A git checkout, Linux and Windows.** Build the new version from source. Windows
  has no automatic check or notice; use `bezel update --check`.

## How an update is installed

`bezel update`:

1. downloads `SHA256SUMS` and the archive from the GitHub release, over HTTPS
   (TLS 1.2 or newer), into a private folder next to `share/bezel`;
2. refuses the archive unless its SHA-256 matches;
3. on macOS, verifies the unpacked `bezel` program with `codesign --verify --strict`
   against the Apple Developer ID certificate, identifier (`bezel`), and release
   team (`T63VT9UAY2`) before running it;
4. checks that the new `bezel` runs and, if Clack is installed, that it can
   build an app with your version of Clack;
5. swaps the new `share/bezel` for the old one, then the new program for the old
   one. Each swap is a single step.

If a step fails, the swap is undone, your version stays and the download is
deleted. If the computer stops in the middle, the next `bezel` command first tries
to put the matching files back. If it cannot, the next install refuses to go
ahead and asks you to run `make install` again. Only one update runs at a time.

The old version stays in `share/bezel.previous` until the new one has completed a
command. If every command fails, it goes after a week. After that, `--rollback`
downloads and checks the old release instead.

On macOS the code signature proves that the downloaded `bezel` executable was
signed by the release team, and is checked before it is run. The `SHA256SUMS`
checksum comes from the same GitHub release as the archive: on other systems,
and for the bundled source files beside the executable, the checksum catches a
damaged download, not a compromised release.

## Files

| File | Contents |
| --- | --- |
| `~/Library/Caches/bezel/update.json` | Last check and its result, last notice, skipped version |
| `~/.config/bezel/settings.json` | Your two switches, only while one is not at its default |
| `share/bezel/.previous` and `share/bezel/.tried` | The version an update replaced, and the last automatic install |

On Linux the first is in `~/.cache/bezel`. `XDG_CACHE_HOME` and
`XDG_CONFIG_HOME` move the first two, which only you can read.
`bezel update --auto off` deletes the first, and the second too unless you
turned notices off. With the record gone, the next check may come the same day.
A switch in a settings file that `bezel` cannot read counts as off.

For testing, `BEZEL_UPDATE_API` and `BEZEL_RELEASE_BASE` replace the release
record and the download location. They accept only local `file://` addresses.

## A notice in your app

Add this to `bezel.toml`, with the public GitHub repository that holds your
releases, and build:

```toml
[updates]
repo = "owner/name"
```

Your releases need `x.y.z` tags, such as `v1.2.3`, and `[app] version` must say
which one the build is.

- A couple of seconds after the window opens, native code asks for the latest
  release, at most once in 24 hours. It is one anonymous request to
  `https://api.github.com/repos/owner/name/releases/latest` with the User-Agent
  `bezel-update-check`, made by the system's `/usr/bin/curl` with a 4 second
  limit. Your page gets no network access.
- A newer stable release shows one line at the bottom of the window: **Open
  release page**, **Later** (not again for a day) and **Skip** (not again until a
  newer release).
- The bar sits over the bottom of the page. While it is up `--bezel-update-height` is set on the root element: leave
  that much room, for example `body { padding-bottom: var(--bezel-update-height, 0px) }`.
- Nothing is downloaded or installed.
- Never in a mirror or a headless run, under `CI` or a coding agent, or with
  `BEZEL_NO_UPDATE_CHECK` or `<APP NAME>_NO_UPDATE_CHECK` set (for "Good Night",
  `GOOD_NIGHT_NO_UPDATE_CHECK`).
- On macOS the app menu has **Check for Updates Automatically**, on by default.
  Linux has no such menu item. Windows builds show no notice yet.

Two small files, both readable only by their owner, for an app called
"Good Night" on macOS:

- `~/Library/Caches/good-night/update.json`: when it last asked, what it found,
  what you skipped and why the last check failed.
- `~/Library/Application Support/good-night/updates-off`: there only while the
  menu item is off.
