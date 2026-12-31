# Submitting an Official Streaming Service to StreamRoster

> **Full guide:** See [**`docs/SUBMITTING.md`**](docs/SUBMITTING.md) for the complete field
> reference, `.well-known` and DNS TXT examples, third-party cloud ingest rules, and
> troubleshooting.

StreamRoster is an **official-only**, opt-in registry of streaming service definitions (`data/catalog.json`).
We do **not** accept unofficial, third-party, or community-scraped platform entries. Every service
listed in StreamRoster must be submitted and maintained directly by an official representative of that
platform or relay, and **every submission is held for manual maintainer review** (nothing auto-merges
into `main`).

## Requirements for listing a service

1. **Official operator domain verification:** You must prove control of the service's root domain
   (from `website`) via either:
   - `https://<root-domain>/.well-known/streamroster.json` (automatically covers `<root-domain>` and
     all `*.<root-domain>` subdomains), or
   - a DNS TXT record at `_streamroster.<root-domain>`.
2. **Domain binding on web links:** `verified_docs`, `more_info_link`, `stream_key_link`,
   `multitrack_video_configuration_url`, and `multitrack_video_learn_more_link` must belong to your
   verified root domain (or its subdomains).
3. **No shadowing official built-in services:** Your `service.name` must not match a service
   already shipped in the upstream default list. (CI rejects conflicts automatically, and the
   plugin enforces the same rule at runtime.)
4. **Working, publicly resolvable ingest URLs:**
   - Every server URL must use `rtmps://`, `rtmp://`, or `https://` and resolve publicly.
   - If your ingest URLs use a **second domain you own**, publish the same verification token on
     that domain too so it verifies automatically.
   - If your ingest URLs use a **third-party cloud ingest provider** you do not control (such as
     AWS IVS `*.live-video.net`, Mux, or Cloudflare Stream), note it in your submission -- it will be
     highlighted for manual review against your `verified_docs`.
   - Do **not** set `"common"` in `data/catalog.json` (users choose which services to opt into
     and pin inside the plugin UI).
5. **Honest settings:** Only list codecs (`h264`, `hevc`, `av1`) and bitrates your ingest actually
   accepts without dropping connections.

## Recommended way to submit (GitHub Issue Form + automated verification)

1. Open a new issue using the **Official Service Submission / Update** form (`.github/ISSUE_TEMPLATE/submit-service.yml`)
   and paste your single entry JSON object.
2. The bot immediately checks schema, formatting, domain binding, and upstream anti-shadowing rules.
   If anything fails, edit the issue description to fix it and the bot re-checks automatically.
3. Once formatting passes, the bot posts a one-time challenge token (`v=sr1; id=<id>; token=<hex>`)
   with copy-paste instructions for `.well-known/streamroster.json` and `_streamroster.<domain>` TXT.
4. Publish the token on your root domain (and any owned secondary ingest domain), then comment
   **`/verify`** on the issue.
5. After verification succeeds, the bot formats `data/catalog.json` (sorted alphabetically by `id`,
   incrementing `revision`), records the audit entry in `registry/owners.json`, and opens a Pull
   Request held for manual maintainer review.

## Local validation (optional)

Before submitting, you can validate a local copy of `data/catalog.json`:

```bash
python3 scripts/validate_catalog.py data/catalog.json --check-upstream --check-format --check-domain-binding
```

*Note: Submissions are judged strictly on accuracy, verifiability, and working live endpoints.
Whatever tools you used to prepare your JSON, you are responsible for testing and standing behind
every line you submit.*

## Removal or updates

Platform representatives can open a new **Official Service Submission / Update** issue at any time
to update server lists, migrate to RTMPS, add Enhanced Broadcasting
(`multitrack_video_configuration_url`), or request removal once a service is added upstream.
