# Agentic Reader

A desktop PDF reader with a Claude chat pane that knows what you are reading. Each prompt carries the open file, the current page and your selection, so you can ask about a passage without copying it.

![Agentic Reader with a lecture slide open and a chat answering a question about the selected text](docs/screenshot.png)

The app is C++ with wxWidgets and renders PDFs with Poppler. Chat runs through a Python sidecar on the Claude Agent SDK, which the app talks to over stdio.

## Features

- PDF viewing with zoom, fit width or page, continuous or single-page layout, and fullscreen presentation (F11). Slide decks open in single-page mode.
- Text selection, copy and a find bar.
- Chat pane that sends the file, page and selection with each prompt. "Ask about selection" (Ctrl+Shift+A) quotes the selection into the input.
- Projects are folders of PDFs. Each project has `CLAUDE.md` instructions, saved chats you can resume, and a remembered page per file.
- Tool use beyond Read, Glob and Grep asks for permission first.

## Build

Needs CMake 3.25+, Ninja, a C++20 compiler, [vcpkg](https://github.com/microsoft/vcpkg) and Python 3.11+. On Linux, vcpkg's ports also need the system packages listed in `.github/workflows/build.yml`. The first vcpkg build takes a while.

```
export VCPKG_ROOT=$HOME/vcpkg
cmake -B build -S . -G Ninja -DCMAKE_TOOLCHAIN_FILE=$VCPKG_ROOT/scripts/buildsystems/vcpkg.cmake
cmake --build build
```

The default is an optimised build with debug symbols (`RelWithDebInfo`). Add `-DCMAKE_BUILD_TYPE=Debug` to the first command for a Debug build.

Set up the sidecar:

```
(cd sidecar && python -m venv .venv && .venv/bin/pip install -e '.[dev]')
```

## Flatpak (Linux)

Needs `flatpak` and `flatpak-builder`. It builds wxWidgets and Poppler too, so the first run takes a while.

```
flatpak remote-add --user --if-not-exists flathub https://dl.flathub.org/repo/flathub.flatpakrepo
(cd sidecar && .venv/bin/pip install -e '.[build]' && .venv/bin/python scripts/build_binary.py)
flatpak-builder --user --install --install-deps-from=flathub --force-clean build-flatpak packaging/linux/io.github.zaid.AgenticReader.yml
flatpak run io.github.zaid.AgenticReader
```

## Installer (Windows)

Needs [Inno Setup](https://jrsoftware.org/isinfo.php) 6.3+, whose installer does not put `ISCC` on `PATH`. The path below is its default for all users. In an x64 Visual Studio developer prompt with PowerShell, after the CMake build and the sidecar's `pip install -e '.[build]'`:

```
python sidecar\scripts\build_binary.py
.\packaging\windows\stage.ps1
Copy-Item sidecar\dist\reader-sidecar\* build-windows\reader-sidecar -Recurse
& "${env:ProgramFiles(x86)}\Inno Setup 6\ISCC.exe" /DAppVersion=0.1.0 packaging\windows\agentic-reader.iss
```

The installer lands in `build-windows\installer`. It installs for the current user and needs no admin rights. The `installer` job in `.github/workflows/build.yml` does the same and tests the result. It signs the app, the uninstaller and the installer if the repository has the secrets `WINDOWS_CERT_PFX` (the `.pfx` file in base64) and `WINDOWS_CERT_PASSWORD`.

## App (macOS)

Needs a Mac with Apple silicon. The app runs on macOS 13 and later. Delete a `build` folder from before the app was built for macOS 13, because its cache keeps an empty deployment target. After the CMake build:

```
(cd sidecar && .venv/bin/pip install -e '.[build]' && .venv/bin/python scripts/build_binary.py)
packaging/macos/stage.sh
ditto sidecar/dist/reader-sidecar "build-macos/Agentic Reader.app/Contents/Resources/reader-sidecar"
packaging/macos/sign_and_notarize.sh "build-macos/Agentic Reader.app" build-macos/dmg/agentic-reader-0.1.0-macos-arm64.dmg
```

Open the `.dmg` and drag the app to Applications. Without a certificate the app is signed ad hoc, so macOS blocks it after a download until you allow it in System Settings > Privacy & Security.

The `dmg` job in `.github/workflows/build.yml` does the same and tests the result. It signs and notarizes the app if the repository has these secrets, all five or none:

- `MACOS_CERT_P12`: a "Developer ID Application" certificate with its key, the `.p12` file in base64
- `MACOS_CERT_PASSWORD`: the password of that file
- `MACOS_NOTARY_KEY`: an App Store Connect API key, the `.p8` file in base64
- `MACOS_NOTARY_KEY_ID` and `MACOS_NOTARY_ISSUER`: its key ID and issuer ID

## Run

The app looks for a `reader-sidecar` executable next to itself (on macOS in `Contents/Resources`), then in a `reader-sidecar` folder there. On Linux it looks in `../lib/agentic-reader/reader-sidecar/` instead of that folder. From a source build, point it at the venv instead:

```
READER_SIDECAR_CMD=$PWD/sidecar/.venv/bin/reader-sidecar ./build/app/agentic-reader [file.pdf]
```

On macOS the program is `build/app/agentic-reader.app/Contents/MacOS/agentic-reader`.

Claude needs `pdftoppm` from Poppler to read PDF pages. Viewing PDFs does not need it. Install it with `sudo apt install poppler-utils` on Debian and Ubuntu, or `brew install poppler` on macOS. The chat pane says so when it is missing.

Open Edit > Preferences to set up Claude:

- Anthropic API key. Stored in the system keyring (libsecret, Credential Manager or Keychain).
- Model. Blank uses the SDK default.
- "Use my local Claude Code login (developer)". Skips the key and uses your `~/.claude` login. For personal use only.
- "Use my claude.ai connectors". Needs the local login.

## Claude usage

Each question sends the conversation so far, so the app keeps the fixed part of the prompt small and asks for the 1-hour prompt cache. To choose the cache yourself, set `CLAUDE_CODE_PROMPT_CACHE_TTL`, `FORCE_PROMPT_CACHING_5M` or `DISABLE_PROMPT_CACHING`. Skills in a project's `.claude/skills` are not loaded.

`scripts/usage_check.py PROJECT` asks three short questions about one page and prints the tokens, cost and tools of each reply. With `--check all` it asks five and checks which pages Claude reads. It uses your Claude login.

### Lower usage

- Stay in one chat for one document. Claude can then answer from pages it has already read.
- Start a new chat for another document, so its questions do not send the old conversation.
- Pick a smaller model in Edit > Preferences for simple questions.

## Projects

Open a folder with Project > Open Project (Ctrl+Shift+O). The layout is:

```
MyProject/
├─ CLAUDE.md                 project instructions (Project > Instructions)
├─ *.pdf
└─ .reader/project.json      open files, last page per file, saved chats
```

A chat gets the text of `CLAUDE.md` when it starts and keeps it, also when you resume it. Changes apply to new chats. At most 40,000 characters are used, and `@path` imports are not followed. A `CLAUDE.md` that links to a file outside the folder is ignored.

Nothing else in the folder sets up Claude. Settings, hooks, permissions, agents and commands in `.claude`, and servers in `.mcp.json`, are ignored, and scheduled prompts are off. Bash, Edit, Write and the web tools always ask, even for commands like `git status`. Check git commands in a folder from someone else before you allow them: git can run programs named in the folder's `.git/config`. Your own Claude Code settings are not used either, and Claude keeps no memory between chats in the app. Put lasting instructions in Project > Instructions.

The app also does not read or write links in `.reader/`.

## Shortcuts

| Key | Action |
| --- | --- |
| Ctrl+O | Open file |
| Ctrl+Shift+O | Open project |
| Ctrl+F | Find |
| Ctrl+Shift+A | Ask about selection |
| Ctrl+L | Focus chat input |
| Ctrl+N | New chat |
| Ctrl+Tab, Ctrl+Shift+Tab | Next and previous chat |
| Ctrl+Shift+L | Switch continuous and single-page layout |
| F11 | Fullscreen |

## Layout

| Path | Contents |
| --- | --- |
| `app/src` | wx app: PDF view, chat pane, projects, settings |
| `sidecar/` | Python sidecar. Protocol in `sidecar/PROTOCOL.md` |
| `tests/` | doctest suites, test PDFs, acceptance steps |
| `scripts/` | headless screenshot and clean-environment helpers |
| `packaging/` | Flatpak manifest, desktop entry, icon, Windows installer script, macOS signing script |
| `triplets/` | vcpkg build settings for macOS |
| `tasks/` | milestone task files and agent workflow docs |
