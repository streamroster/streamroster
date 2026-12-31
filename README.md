# StreamRoster

[Security & Design](#security--design-principles) | [Installation](#installation-obs-studio-33) | [Submit a Service](docs/SUBMITTING.md) | [Catalog](data/catalog.json)

An open-source, strictly opt-in registry of **officially maintained** streaming service presets
(`rtmp-services`) for live broadcasting software (tested on OBS Studio 33).

Many live streaming platforms, multistream relays, and emerging networks are not included in
built-in service dropdowns, forcing creators to configure `Custom...` RTMP servers and encoder
settings by hand, and blocking features like Enhanced Broadcasting (`multitrack_video_configuration_url`)
that require a named service entry.

**StreamRoster** lets platforms publish their own verified service definitions and lets creators opt
in without forking their streaming software, running opaque installers, or freezing official
upstream service updates.

## Security & design principles

- **Official-only entries:** Only services submitted and maintained directly by their platform
  operators are listed, with no unofficial or community-guessed endpoints.
- **Strictly opt-in:** Installing StreamRoster modifies nothing until you open
  **`Tools -> StreamRoster...`**, check the service(s) you use, and click **Apply**.
- **Never shadows official built-in services:** Hard-enforced in both CI and the C++ runtime:
  StreamRoster will never overwrite, modify, or spoof any service shipped in the official upstream
  list.
- **Preserves official service updates:** Never modifies or freezes `package.json`. When official
  service-list updates arrive, StreamRoster keeps all upstream updates intact and cleanly merges your
  selected services back in.
- **Zero telemetry, privacy-first catalog updates:** Works 100% offline with the bundled
  `data/catalog.json`. Clicking **Check for Updates** (or opting into startup checks) fetches only
  the static `data/catalog.json` over HTTPS from
  `https://raw.githubusercontent.com/streamroster/streamroster/main/data/catalog.json`, validates it
  through the same strict schema/SSRF/anti-shadowing rules, and never downloads binaries or
  auto-enables new services. Never reads or logs stream keys.
- **Optional native second audio track (VOD / Clean Mix):** Off by default. Lets creators send a
  second AAC audio track (Track 2 by default) to any StreamRoster-managed service without needing
  external Lua scripts, and never overwrites a built-in VOD track encoder.
- **Clean removal:** Click **Remove All Services** at any time to remove every StreamRoster-managed
  entry.

## Included services (opt-in)

See [`data/catalog.json`](data/catalog.json) for the full, human-readable list.

## For platform operators (submitting or updating a service)

StreamRoster uses an automated domain-ownership check (`.well-known/streamroster.json` or DNS TXT)
paired with mandatory manual maintainer review:

- Read the full walkthrough, schema reference, and verification rules in
  [**`docs/SUBMITTING.md`**](docs/SUBMITTING.md).
- Start a submission via the
  [**Official Service Submission / Update**](https://github.com/streamroster/streamroster/issues/new?template=submit-service.yml)
  form.

## Installation (OBS Studio 33+)

Download the portable archive for your OS from the
[Releases](https://github.com/streamroster/streamroster/releases) page (and optionally verify it
against `SHA256SUMS.txt`):

- **Windows (x64):** Extract `streamroster-windows-x64.zip` into
  `C:\ProgramData\obs-studio\plugins\` so you have
  `C:\ProgramData\obs-studio\plugins\streamroster\streamroster.dll` and `data\`.
- **Linux (x86_64):** Extract `streamroster-linux-x86_64.tar.gz` into
  `~/.local/share/obs-studio/plugins/` so you have
  `~/.local/share/obs-studio/plugins/streamroster/streamroster.so` and `data/`.
- **macOS (Universal):** Extract `streamroster-macos-universal.zip` into
  `~/Library/Application Support/obs-studio/plugins/` so you have
  `~/Library/Application Support/obs-studio/plugins/streamroster.plugin`.
  Because the bundle is ad-hoc signed rather than notarized with an Apple Developer certificate,
  clear the quarantine flag once if macOS blocks it:
  ```bash
  xattr -dr com.apple.quarantine "$HOME/Library/Application Support/obs-studio/plugins/streamroster.plugin"
  ```

Restart OBS and open **`Tools -> StreamRoster...`**.

## Building locally (Linux)

Requirements: `cmake`, `ninja`, C++20 compiler, `libobs` + `obs-frontend-api` dev packages, and
`Qt6` (`Core`, `Widgets`).

```bash
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure
python3 scripts/validate_catalog.py data/catalog.json
```

### Installing on Linux (OBS 33+)

```bash
cmake --install build --prefix "$HOME/.local/share/obs-studio/plugins"
```

Then restart OBS and open **`Tools -> StreamRoster...`**.

## License & stewardship

Copyright (C) 2026 StreamRoster Contributors. Licensed under GPL-2.0-or-later (see [LICENSE](LICENSE)).

Second audio track attachment incorporates concepts from
[OBS-multitrack-stream](https://github.com/ratwithacompiler/OBS-multitrack-stream)
(Copyright (C) 2020 RatWithAShotgun, GPL-2.0-or-later).

Initiated by [PSiStream](https://psistream.com) and open to official platform submissions.
StreamRoster is an independent open-source project and is not affiliated with or endorsed by the
OBS Project.
