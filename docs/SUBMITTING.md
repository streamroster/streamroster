# Submitting an Official Streaming Service to StreamRoster

StreamRoster is an **official-only**, opt-in catalog of streaming service definitions
([`data/catalog.json`](../data/catalog.json)). Every listing must be submitted and maintained by an
official operator of the service, verified against the service's root domain, and **manually
reviewed** by a maintainer before merging into `main`. Nothing auto-merges.

---

## Quick Overview

1. Open the [**Official Service Submission / Update**](https://github.com/streamroster/streamroster/issues/new?template=submit-service.yml) issue form and paste your service entry JSON.
2. The bot runs schema, formatting, domain-binding, and upstream OBS anti-shadowing checks automatically.
3. Once checks pass, the bot replies with a one-time challenge token (`id` + `token`).
4. Publish the token on your root domain via **`.well-known/streamroster.json`** or a **DNS TXT** record.
5. Comment **`/verify`** on the issue.
6. The bot verifies domain ownership, formats `data/catalog.json`, updates `registry/owners.json`, and opens a Pull Request held for manual maintainer review.
7. After the PR is merged, you may delete the temporary verification file or TXT record.

---

## Step 1: Prepare Your Service Entry JSON

Your submission must be a single JSON object matching the schema below:

```json
{
  "id": "example-stream",
  "category": "Live Streaming Platform",
  "maintainer": "Example Streaming Inc.",
  "description": "Short one-line description of your service.",
  "website": "https://example.com",
  "verified_docs": "https://example.com/docs/rtmp",
  "service": {
    "name": "Example Stream",
    "more_info_link": "https://example.com/docs/rtmp",
    "stream_key_link": "https://example.com/dashboard/stream",
    "servers": [
      {
        "name": "Automatic (Recommended)",
        "url": "rtmps://ingest.example.com/live"
      }
    ],
    "recommended": {
      "keyint": 2
    },
    "supported video codecs": [
      "h264"
    ]
  }
}
```

### Entry-Level Fields

| Field | Required | Rules |
| --- | --- | --- |
| `id` | Yes | Lowercase slug matching `^[a-z0-9][a-z0-9-]{1,47}$` (e.g. `psistream`). Must be unique. |
| `category` | Yes | Short category label (e.g. `Live Streaming Platform`, `Multistream Relay`). |
| `maintainer` | Yes | Official company, organization, or operator name. |
| `description` | Yes | Concise one-line description displayed in the StreamRoster UI. |
| `website` | Yes | Public `https://` URL on your service's domain (must be a DNS domain, not an IP literal). Defines the **root domain** used for verification. |
| `verified_docs` | Yes | Public `https://` documentation page on your root domain (or subdomain) that lists your ingest host(s). |
| `service` | Yes | OBS `rtmp-services` object (see below). |

### `service` Object Fields

| Field | Required | Rules |
| --- | --- | --- |
| `name` | Yes | Display name shown in OBS. Must not match any existing upstream OBS built-in service or another StreamRoster entry. |
| `servers` | Yes | Non-empty array of `{"name": "...", "url": "..."}` objects. Each `url` must use `rtmps://`, `rtmp://`, or `https://` on a public host. |
| `more_info_link` | No | `https://` URL on your verified root domain (or subdomain). |
| `stream_key_link` | No | `https://` URL on your verified root domain (or subdomain). |
| `multitrack_video_configuration_url` | No | `https://` Enhanced Broadcasting config endpoint on your verified root domain (or subdomain). |
| `multitrack_video_name` | No | Label for multitrack/Enhanced Broadcasting (e.g. `Enhanced Broadcasting`). |
| `multitrack_video_learn_more_link` | No | `https://` URL on your verified root domain (or subdomain). |
| `protocol` | No | One of `RTMP`, `RTMPS`, or `HLS`. |
| `recommended` | No | Optional object with allowed keys and bounds below. |
| `supported video codecs` | No | Non-empty array containing any of `h264`, `hevc`, `av1`. Only list codecs your ingest reliably accepts. |

**Disallowed fields:**
- Do **not** include `"common"` inside `service` (StreamRoster controls visibility via user opt-in).
- Do **not** include private, loopback, link-local, `.local`, `.internal`, or credential-bearing URLs.

**Allowed `recommended` keys and bounds:**
- `keyint`: integer `1` to `10`
- `max video bitrate`: integer `100` to `100000`
- `max audio bitrate`: integer `32` to `512`
- `max fps`: integer `1` to `240`
- `bframes`: integer `0` to `8`
- `profile`: `"baseline"`, `"main"`, or `"high"`
- `supported resolutions`: non-empty array of `WxH` strings (e.g. `"1920x1080"`)

---

## Step 2: Open the Submission Issue

1. Go to [**New Issue -> Official Service Submission / Update**](https://github.com/streamroster/streamroster/issues/new?template=submit-service.yml).
2. Select **New official service** or **Update existing service**.
3. Paste your JSON object into **Service Entry JSON**.
4. Confirm both **Official Operator Attestation** checkboxes and submit.

The bot immediately validates your JSON. If any check fails, it replies with the exact errors; edit
the issue description to fix them and the bot re-checks automatically.

---

## Step 3: Prove Root-Domain Ownership

Once formatting and policy checks pass, the bot replies with a one-time challenge token tied to
your issue, service `id`, and root domain. Complete **either** Option A or Option B.

Verifying your root domain (`example.com`) automatically covers `example.com` and all of its
subdomains (`*.example.com`, such as `ingest.example.com` and `docs.example.com`).

### Option A: `.well-known` JSON on Your Root Domain (Recommended)

Serve the exact JSON from the bot comment at:

```text
https://<root-domain>/.well-known/streamroster.json
```

Example:

```json
{
  "version": 1,
  "id": "example-stream",
  "token": "0123456789abcdef0123456789abcdef"
}
```

Requirements for `.well-known` fetches:
- Valid HTTPS certificate on port `443` matching `<root-domain>`.
- Resolves strictly to public IP addresses (no private/internal IPs).
- Response size under 64 KiB and JSON content (not `text/html`).
- No cross-domain redirects (only same-host or apex <-> `www` HTTPS redirects are followed).

### Option B: DNS TXT Record

Create a TXT record at `_streamroster.<root-domain>` with the exact value from the bot comment:

```text
v=sr1; id=example-stream; token=0123456789abcdef0123456789abcdef
```

You can confirm DNS propagation before commenting `/verify`:

```bash
dig +short TXT _streamroster.example.com @1.1.1.1
```

Or on Windows / Linux / macOS with `nslookup`:

```bash
nslookup -type=TXT _streamroster.example.com 1.1.1.1
```

*(Why does `dig +short TXT example.com` not show it? Because `_streamroster.example.com` is a
separate DNS name from the bare root `example.com`. Query `_streamroster.<root-domain>` directly.)*

---

## Step 4: Secondary and Third-Party Ingest Domains

Ingest URLs in `servers[]` fall into three cases:

1. **Subdomains of your root domain** (e.g. `us-east.ingest.example.com` when `website` is
   `https://example.com`):
   - Covered automatically when `example.com` is verified. No extra steps needed.
2. **A second domain you own** (e.g. website on `example.tv`, ingest on `ingest.examplecdn.net`):
   - Publish the **same** `.well-known/streamroster.json` or `_streamroster.examplecdn.net` DNS TXT
     token on the second domain. The bot verifies both automatically.
3. **A third-party cloud ingest provider you do not control** (e.g. AWS IVS
   `*.global-contribute.live-video.net`, Mux, Cloudflare Stream):
   - You cannot add a `.well-known` file or TXT record to a third-party cloud domain.
   - Verify your platform's own root domain as usual, mention the cloud ingest provider in the
     issue **Notes**, and make sure your `verified_docs` page publicly lists the ingest URL. The
     bot will flag the third-party ingest domain clearly in the PR for manual maintainer review.

---

## Step 5: Run `/verify` and Wait for Manual Review

1. Once your `.well-known` file or DNS TXT record is live, comment **`/verify`** on the issue.
   *(Only the issue author or repository maintainers can run `/verify`.)*
2. The bot re-validates your JSON, checks `.well-known` and DNS TXT live, runs DNS resolution
   checks on your ingest hosts, and opens a Pull Request updating `data/catalog.json` (sorted
   alphabetically by `id`, incrementing `revision`) and `registry/owners.json`.
3. A maintainer reviews the PR diff, verification report, and `verified_docs`, then merges it into
   `main`.
4. After the PR is merged (or once verification succeeds), you can safely remove the temporary
   `.well-known/streamroster.json` file or `_streamroster` DNS TXT record.

---

## Updating or Removing an Existing Service

- **Updating:** Open a new **Official Service Submission / Update** issue with **Update existing
  service** selected and your full updated JSON object. The bot enforces that an existing `id`
  remains bound to its verified root domain in `registry/owners.json`.
- **Changing root domains:** Domain transfers for an existing `id` are rejected by the bot and
  require direct maintainer review.
- **Removing:** Open an issue from your verified domain/account requesting removal (for example,
  once your service is accepted into upstream OBS Studio).

---

## Troubleshooting

- **"Expected JSON ..., got HTML (`text/html`)"**: Your web server or CDN is redirecting
  `/.well-known/streamroster.json` to an HTML 404/SPA page. Configure a static JSON route or use
  Option B (DNS TXT).
- **"Refusing cross-domain redirect"**: Serve `/.well-known/streamroster.json` directly on your
  root domain (or `www.<root-domain>`) without redirecting to another domain, or use Option B.
- **"No TXT records found"**: Wait 1 to 5 minutes for DNS propagation, confirm with
  `dig +short TXT _streamroster.<root-domain> @1.1.1.1`, and comment `/verify` again. Make sure
  your DNS host did not double-append your domain (e.g. `_streamroster.example.com.example.com`).
- **"host '...' must belong to root domain '...'"**: All HTTPS metadata links (`verified_docs`,
  `more_info_link`, `stream_key_link`, `multitrack_video_*`) must live on the same root domain as
  `website`.
- **"Submission ... has no changes compared to the existing catalog entry"**: No-op updates are
  rejected so `revision` is not bumped unnecessarily.

---

## Optional Local Validation

You can test a local copy of `data/catalog.json` before submitting:

```bash
python3 scripts/validate_catalog.py data/catalog.json --check-upstream --check-format --check-domain-binding
```
