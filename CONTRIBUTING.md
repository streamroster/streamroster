# Submitting an Official Streaming Service to StreamRoster

StreamRoster is an **official-only**, opt-in registry of streaming service definitions (`data/catalog.json`).
We do **not** accept unofficial, third-party, or community-scraped platform entries. Every service
listed in StreamRoster must be submitted and maintained directly by an official representative of that
platform or relay.

## Requirements for listing a service

1. **Official operator submissions only:** Pull requests must be opened by (or verifiable via) an
   official representative of the service, with a clear `maintainer` name and `verified_docs` link
   pointing to your public RTMP/RTMPS documentation that lists the exact ingest host(s).
2. **No shadowing official built-in services:** Your `service.name` must not match a service
   already shipped in the upstream default list. (CI rejects conflicts automatically, and the
   plugin enforces the same rule at runtime.)
3. **Working, publicly resolvable ingest URLs:**
   - Every server URL must use `rtmps://`, `rtmp://`, or `https://` and resolve publicly.
   - `stream_key_link`, `more_info_link`, and `multitrack_video_configuration_url` (if provided)
     must use `https://`.
   - Do **not** set `"common"` in `data/catalog.json` (users choose which services to opt into
     and pin inside the plugin UI).
4. **Honest settings:** Only list codecs (`h264`, `hevc`, `av1`) and bitrates your ingest actually
   accepts without dropping connections.

## How to submit

1. Fork this repository, add your entry to `data/catalog.json` (alphabetical by `id`), and increment
   `"revision"` by 1.
2. Validate locally:
   ```bash
   python3 scripts/validate_catalog.py data/catalog.json --check-upstream
   ```
3. Open a pull request with:
   - Your role/relationship to the platform.
   - A link to your public documentation confirming the ingest URL(s).
   - Confirmation that you tested a live publish against the listed URL(s).

*Note: Submissions are judged strictly on accuracy, verifiability, and working live endpoints.
Whatever tools you used to prepare your JSON, you are responsible for testing and standing behind
every line you submit.*

## Removal or updates

Platform representatives can open a PR at any time to update server lists, migrate to RTMPS, add
Enhanced Broadcasting (`multitrack_video_configuration_url`), or remove a service once it is added
upstream.
