#!/usr/bin/env python3
"""Verify official StreamRoster service submissions via .well-known or DNS TXT.

Runs inside GitHub Actions from trusted main-branch code and prepares a
manual-review Pull Request updating data/catalog.json and registry/owners.json.
Never auto-merges into main.
"""

import argparse
from datetime import datetime, timezone
import hmac
import http.client
import json
import os
import re
import secrets
import socket
import ssl
import sys
import urllib.error
import urllib.parse
import urllib.request
from pathlib import Path

# Allow importing validate_catalog from the same scripts/ directory.
sys.path.insert(0, str(Path(__file__).resolve().parent))
import validate_catalog as vc

MAX_WELL_KNOWN_BYTES = 65536
MAX_REDIRECTS = 2
MAX_SECONDARY_DOMAINS = 5
HTTP_TIMEOUT_SECONDS = 10.0
MIN_MATURE_DOMAIN_DAYS = 180

CHALLENGE_MARKER_RE = re.compile(
    r"<!--\s*streamroster-challenge:\s*(\{[^\n<>]{1,512}\})\s*-->"
)
CODE_FENCE_RE = re.compile(r"```(?:json)?\s*\n(.*?)\n```", re.DOTALL | re.IGNORECASE)
BOT_LOGIN = "github-actions[bot]"
MAINTAINER_ASSOCIATIONS = {"OWNER", "MEMBER", "COLLABORATOR"}

DOH_ENDPOINTS = (
    ("cloudflare", "https://cloudflare-dns.com/dns-query"),
    ("google", "https://dns.google/resolve"),
)


class PinnedHTTPSConnection(http.client.HTTPSConnection):
    """HTTPSConnection that connects to a pre-validated IP while preserving SNI and cert checks."""

    def __init__(
        self,
        host: str,
        pinned_ip: str,
        port: int = 443,
        timeout: float = HTTP_TIMEOUT_SECONDS,
        context: ssl.SSLContext | None = None,
    ):
        super().__init__(host, port=port, timeout=timeout, context=context)
        self._pinned_ip = pinned_ip

    def connect(self) -> None:
        raw_sock = socket.create_connection(
            (self._pinned_ip, self.port), self.timeout, self.source_address
        )
        self.sock = self._context.wrap_socket(raw_sock, server_hostname=self.host)


def sanitize_inline(text: str, max_len: int = 120) -> str:
    clean = re.sub(r"[\r\n\t]+", " ", str(text)).strip()
    clean = clean.replace("`", "'")
    return clean[:max_len]


def parse_issue_sections(body: str) -> dict[str, str]:
    """Parse GitHub Issue Form markdown headings (### Heading) into a dict."""
    sections: dict[str, str] = {}
    current_heading: str | None = None
    lines: list[str] = []

    for line in body.replace("\r\n", "\n").split("\n"):
        if line.startswith("### "):
            if current_heading is not None:
                sections[current_heading] = "\n".join(lines).strip()
            current_heading = line[4:].strip().lower()
            lines = []
        elif current_heading is not None:
            lines.append(line)

    if current_heading is not None:
        sections[current_heading] = "\n".join(lines).strip()

    return sections


def extract_entry_from_issue_body(body: str) -> tuple[dict | None, str, str | None]:
    """Return (parsed_entry, submission_type, error_message)."""
    sections = parse_issue_sections(body or "")
    sub_type = sections.get("submission type", "New service").strip() or "New service"

    raw_json_section = sections.get("service entry json", "")
    if not raw_json_section:
        # Fallback: look for a fenced JSON block anywhere in the issue body.
        m = CODE_FENCE_RE.search(body or "")
        if m:
            raw_json_section = m.group(1).strip()
        else:
            return None, sub_type, "Missing 'Service Entry JSON' section in issue body."

    fence_match = CODE_FENCE_RE.search(raw_json_section)
    candidate = fence_match.group(1).strip() if fence_match else raw_json_section.strip()

    try:
        parsed = json.loads(candidate)
    except json.JSONDecodeError as exc:
        return None, sub_type, f"Invalid JSON in 'Service Entry JSON': {exc}"

    if not isinstance(parsed, dict):
        return None, sub_type, "Service entry JSON must be a single JSON object (not an array)."

    return parsed, sub_type, None


def collect_ingest_domains(entry: dict, root_domain: str) -> tuple[list[str], list[str], list[str]]:
    """Classify server hostnames into (covered_hosts, secondary_root_domains, ip_hosts)."""
    covered_hosts: list[str] = []
    secondary_roots: list[str] = []
    ip_hosts: list[str] = []

    seen_covered: set[str] = set()
    seen_secondary: set[str] = set()
    seen_ips: set[str] = set()

    for srv in entry.get("service", {}).get("servers", []):
        if not isinstance(srv, dict):
            continue
        url = srv.get("url", "")
        host = (urllib.parse.urlparse(url).hostname or "").strip().lower().rstrip(".")
        if not host:
            continue
        if vc.is_ip_literal(host):
            if host not in seen_ips:
                seen_ips.add(host)
                ip_hosts.append(host)
        elif vc.host_matches_root(host, root_domain):
            if host not in seen_covered:
                seen_covered.add(host)
                covered_hosts.append(host)
        else:
            sec_root = vc.extract_root_domain(host) or host
            if sec_root not in seen_secondary:
                seen_secondary.add(sec_root)
                secondary_roots.append(sec_root)

    return covered_hosts, secondary_roots, ip_hosts


def resolve_and_validate_public_ips(host: str) -> tuple[list[str], str | None]:
    """Resolve A/AAAA records and fail if ANY resolved IP is non-public (SSRF guard)."""
    try:
        infos = socket.getaddrinfo(host, 443, type=socket.SOCK_STREAM)
    except socket.gaierror as exc:
        return [], f"DNS resolution failed for {host}: {exc}"

    ips: list[str] = []
    for info in infos:
        ip_str = str(info[4][0])
        if not vc.is_public_ip(ip_str):
            return [], f"Refusing connection: {host} resolved to non-public IP {ip_str}"
        if ip_str not in ips:
            ips.append(ip_str)

    if not ips:
        return [], f"No IP addresses resolved for {host}"
    return ips, None


def is_allowed_well_known_redirect(orig_host: str, new_host: str) -> bool:
    o = orig_host.strip().lower().rstrip(".")
    n = new_host.strip().lower().rstrip(".")
    if o == n:
        return True
    if n == f"www.{o}" or o == f"www.{n}":
        return True
    return False


def fetch_well_known_json(domain: str) -> tuple[dict | None, str]:
    """Fetch https://<domain>/.well-known/streamroster.json with strict SSRF protection."""
    current_host = domain.strip().lower().rstrip(".")
    current_path = "/.well-known/streamroster.json"

    if not vc.is_public_host(current_host) or vc.is_ip_literal(current_host):
        return None, f"Invalid domain '{domain}'"

    ssl_ctx = ssl.create_default_context()
    ssl_ctx.check_hostname = True
    ssl_ctx.verify_mode = ssl.CERT_REQUIRED

    for _hop in range(MAX_REDIRECTS + 1):
        ips, err = resolve_and_validate_public_ips(current_host)
        if err:
            return None, err

        conn = PinnedHTTPSConnection(
            current_host,
            pinned_ip=ips[0],
            port=443,
            timeout=HTTP_TIMEOUT_SECONDS,
            context=ssl_ctx,
        )
        try:
            conn.request(
                "GET",
                current_path,
                headers={
                    "Host": current_host,
                    "User-Agent": "streamroster-verifier/1.0",
                    "Accept": "application/json",
                },
            )
            resp = conn.getresponse()
            status = resp.status
            headers = resp.headers
            raw = resp.read(MAX_WELL_KNOWN_BYTES + 1)
        except Exception as exc:
            return None, f"HTTPS request to https://{current_host}{current_path} failed: {exc}"
        finally:
            conn.close()

        if status in (301, 302, 303, 307, 308):
            location = headers.get("Location", "").strip()
            if not location:
                return None, f"Redirect ({status}) missing Location header"
            target = urllib.parse.urljoin(f"https://{current_host}{current_path}", location)
            parsed = urllib.parse.urlparse(target)
            if parsed.scheme != "https" or not parsed.hostname:
                return None, f"Refusing non-HTTPS redirect to {target}"
            if parsed.port not in (None, 443):
                return None, f"Refusing redirect to non-443 port in {target}"
            if not is_allowed_well_known_redirect(current_host, parsed.hostname):
                return (
                    None,
                    f"Refusing cross-domain redirect from {current_host} to {parsed.hostname}",
                )
            current_host = parsed.hostname.lower().rstrip(".")
            current_path = parsed.path or "/"
            if parsed.query:
                current_path += f"?{parsed.query}"
            continue

        if status != 200:
            return None, f"HTTP {status} from https://{current_host}{current_path}"

        if len(raw) > MAX_WELL_KNOWN_BYTES:
            return None, f"Response from https://{current_host}{current_path} exceeded {MAX_WELL_KNOWN_BYTES} bytes"

        content_type = (headers.get("Content-Type") or "").lower()
        if "text/html" in content_type:
            return None, f"Expected JSON from https://{current_host}{current_path}, got HTML ({content_type})"

        try:
            payload = json.loads(raw.decode("utf-8"))
        except Exception as exc:
            return None, f"Invalid JSON from https://{current_host}{current_path}: {exc}"

        if not isinstance(payload, dict):
            return None, f"JSON from https://{current_host}{current_path} must be an object"

        return payload, f"https://{current_host}{current_path}"

    return None, f"Too many redirects fetching https://{domain}/.well-known/streamroster.json"


def check_well_known_payload(payload: dict, expected_id: str, expected_token: str) -> tuple[bool, str]:
    if payload.get("version") != 1:
        return False, "well-known JSON must include \"version\": 1"
    if payload.get("id") != expected_id:
        return False, f"well-known JSON 'id' ({payload.get('id')!r}) does not match '{expected_id}'"

    candidates: list[str] = []
    if isinstance(payload.get("token"), str):
        candidates.append(payload["token"].strip())
    if isinstance(payload.get("tokens"), list):
        candidates.extend(t.strip() for t in payload["tokens"] if isinstance(t, str))

    for cand in candidates:
        if hmac.compare_digest(cand, expected_token):
            return True, "Matched challenge token in .well-known/streamroster.json"

    return False, "Challenge token did not match 'token' in .well-known/streamroster.json"


def unquote_dns_txt(raw: str) -> str:
    """Decode RFC 1035 quoted (possibly multi-chunk) TXT record string."""
    chunks = re.findall(r'"((?:\\.|[^"\\])*)"', raw)
    if chunks:
        joined = "".join(chunks)
        return re.sub(r'\\(["\\])', r"\1", joined)
    return raw.strip().strip('"')


def parse_txt_kv(record: str) -> dict[str, str]:
    out: dict[str, str] = {}
    for part in record.split(";"):
        part = part.strip()
        if not part or "=" not in part:
            continue
        k, v = part.split("=", 1)
        out[k.strip().lower()] = v.strip()
    return out


def check_txt_records(records: list[str], expected_id: str, expected_token: str) -> tuple[bool, str]:
    if not records:
        return False, "No TXT records found"

    for rec in records:
        kv = parse_txt_kv(rec)
        if kv.get("v") != "sr1":
            continue
        if kv.get("id") != expected_id:
            continue
        tok = kv.get("token", "")
        if tok and hmac.compare_digest(tok, expected_token):
            return True, "Matched challenge token in DNS TXT record"

    preview = ", ".join(repr(sanitize_inline(r, 80)) for r in records[:3])
    return False, f"TXT record(s) found ({preview}), but none matched v=sr1; id={expected_id}; token=<expected>"


def query_dns_txt_doh(qname: str) -> tuple[list[str], str | None]:
    """Query DNS TXT records via public DNS-over-HTTPS endpoints."""
    last_error = "DoH query failed"
    for provider, base_url in DOH_ENDPOINTS:
        url = f"{base_url}?name={urllib.parse.quote(qname)}&type=TXT"
        req = urllib.request.Request(
            url,
            headers={
                "Accept": "application/dns-json",
                "User-Agent": "streamroster-verifier/1.0",
            },
        )
        try:
            with urllib.request.urlopen(req, timeout=HTTP_TIMEOUT_SECONDS) as resp:
                data = json.loads(resp.read(MAX_WELL_KNOWN_BYTES).decode("utf-8"))
        except Exception as exc:
            last_error = f"{provider} DoH failed: {exc}"
            continue

        status = data.get("Status")
        if status == 3:  # NXDOMAIN
            return [], None
        if status != 0:
            last_error = f"{provider} DoH returned DNS status {status}"
            continue

        answers = data.get("Answer") or []
        records = [
            unquote_dns_txt(str(ans.get("data", "")))
            for ans in answers
            if isinstance(ans, dict) and ans.get("type") == 16 and ans.get("data")
        ]
        return records, None

    return [], last_error


def verify_domain_ownership(domain: str, expected_id: str, expected_token: str) -> dict:
    """Attempt .well-known HTTPS verification first, then DNS TXT fallback."""
    wk_payload, wk_detail = fetch_well_known_json(domain)
    wk_ok = False
    if wk_payload is not None:
        wk_ok, wk_msg = check_well_known_payload(wk_payload, expected_id, expected_token)
        if wk_ok:
            return {
                "verified": True,
                "method": "well-known",
                "domain": domain,
                "detail": f"Verified via {wk_detail}",
            }
        wk_error = f"{wk_detail}: {wk_msg}"
    else:
        wk_error = wk_detail

    txt_host = f"_streamroster.{domain}"
    txt_records, txt_err = query_dns_txt_doh(txt_host)
    if txt_err is None:
        txt_ok, txt_msg = check_txt_records(txt_records, expected_id, expected_token)
        if txt_ok:
            return {
                "verified": True,
                "method": "dns-txt",
                "domain": domain,
                "detail": f"Verified via TXT {txt_host}",
            }
        txt_error = f"{txt_host}: {txt_msg}"
    else:
        txt_error = f"{txt_host}: {txt_err}"

    return {
        "verified": False,
        "method": None,
        "domain": domain,
        "well_known_error": wk_error,
        "dns_txt_error": txt_error,
    }


def query_rdap_domain_age(domain: str) -> dict:
    """Fetch public RDAP registration date for reviewer context (fail-open)."""
    url = f"https://rdap.org/domain/{urllib.parse.quote(domain)}"
    req = urllib.request.Request(
        url,
        headers={
            "Accept": "application/rdap+json, application/json",
            "User-Agent": "streamroster-verifier/1.0",
        },
    )
    try:
        with urllib.request.urlopen(req, timeout=HTTP_TIMEOUT_SECONDS) as resp:
            data = json.loads(resp.read(262144).decode("utf-8"))
    except Exception as exc:
        return {"ok": False, "summary": f"Unavailable ({exc})"}

    events = data.get("events") or []
    reg_date_str: str | None = None
    for ev in events:
        if isinstance(ev, dict) and ev.get("eventAction") == "registration":
            reg_date_str = str(ev.get("eventDate", "")).strip()
            break

    if not reg_date_str:
        return {"ok": False, "summary": "Registration date not listed in RDAP"}

    try:
        norm = reg_date_str.replace("Z", "+00:00")
        reg_dt = datetime.fromisoformat(norm)
        if reg_dt.tzinfo is None:
            reg_dt = reg_dt.replace(tzinfo=timezone.utc)
        age_days = (datetime.now(timezone.utc) - reg_dt).days
        young = age_days < MIN_MATURE_DOMAIN_DAYS
        return {
            "ok": True,
            "age_days": age_days,
            "young": young,
            "created": reg_dt.strftime("%Y-%m-%d"),
            "summary": f"{age_days} days (registered {reg_dt.strftime('%Y-%m-%d')})",
        }
    except Exception as exc:
        return {"ok": False, "summary": f"Unparseable registration date '{reg_date_str}' ({exc})"}


def check_ingest_dns_resolution(entry: dict) -> list[dict]:
    results: list[dict] = []
    seen: set[str] = set()
    for srv in entry.get("service", {}).get("servers", []):
        if not isinstance(srv, dict):
            continue
        host = (urllib.parse.urlparse(srv.get("url", "")).hostname or "").strip().lower().rstrip(".")
        if not host or host in seen:
            continue
        seen.add(host)
        if vc.is_ip_literal(host):
            results.append({"host": host, "ok": vc.is_public_ip(host), "detail": "IP literal"})
            continue
        ips, err = resolve_and_validate_public_ips(host)
        if err:
            results.append({"host": host, "ok": False, "detail": err})
        else:
            results.append({"host": host, "ok": True, "detail": f"Resolved {len(ips)} public IP(s)"})
    return results


def make_challenge_marker(service_id: str, root_domain: str, token: str) -> str:
    payload = json.dumps(
        {"id": service_id, "root_domain": root_domain, "token": token},
        separators=(",", ":"),
        sort_keys=True,
    )
    return f"<!-- streamroster-challenge: {payload} -->"


def extract_bot_challenge(comments: list[dict]) -> dict | None:
    """Return the latest challenge payload authored strictly by github-actions[bot]."""
    latest: dict | None = None
    for comment in comments:
        user = comment.get("user") or {}
        if user.get("login") != BOT_LOGIN or user.get("type") != "Bot":
            continue
        body = comment.get("body") or ""
        for match in CHALLENGE_MARKER_RE.finditer(body):
            try:
                data = json.loads(match.group(1))
            except json.JSONDecodeError:
                continue
            if (
                isinstance(data, dict)
                and isinstance(data.get("id"), str)
                and isinstance(data.get("root_domain"), str)
                and isinstance(data.get("token"), str)
                and len(data["token"]) >= 16
            ):
                latest = data
    return latest


def format_challenge_comment(
    entry: dict,
    root_domain: str,
    token: str,
    secondary_roots: list[str],
    warnings: list[str],
) -> str:
    service_id = entry["id"]
    marker = make_challenge_marker(service_id, root_domain, token)
    wk_json = json.dumps(
        {"version": 1, "id": service_id, "token": token},
        indent=2,
    )
    txt_value = f"v=sr1; id={service_id}; token={token}"

    lines = [
        marker,
        "### Format check passed -- domain verification required",
        "",
        f"Your submission for `{sanitize_inline(service_id)}` (`{sanitize_inline(entry['service']['name'])}`) passed schema, formatting, domain-binding, and upstream anti-shadowing checks.",
        "",
        f"To prove official operator ownership of **`{root_domain}`** (which automatically covers `{root_domain}` and all `*.{root_domain}` subdomains), complete **either** Option A or Option B:",
        "",
        f"#### Option A: `.well-known` on the root domain (recommended)",
        f"Serve this JSON at `https://{root_domain}/.well-known/streamroster.json`:",
        "```json",
        wk_json,
        "```",
        "",
        "#### Option B: DNS TXT record",
        f"Add a TXT record at `_streamroster.{root_domain}` with value:",
        "```text",
        txt_value,
        "```",
    ]

    if secondary_roots:
        lines.extend(
            [
                "",
                "#### Additional ingest domain(s) detected",
                "Your `servers` list uses ingest host(s) outside `" + root_domain + "`:",
            ]
        )
        for sec in secondary_roots[:MAX_SECONDARY_DOMAINS]:
            lines.append(f"- `{sec}`")
        lines.extend(
            [
                "",
                "- **If you own those domain(s):** publish the **same** `.well-known/streamroster.json` or `_streamroster.<domain>` TXT record on them so they verify automatically too.",
                "- **If they belong to a third-party cloud ingest provider you do not control** (e.g., AWS IVS `live-video.net`, Mux, Cloudflare Stream): you do not need to verify them -- they will be flagged clearly for manual maintainer review.",
            ]
        )

    if warnings:
        lines.extend(["", "#### Reviewer heads-up (informational)"])
        for w in warnings:
            lines.append(f"- {w}")

    lines.extend(
        [
            "",
            "Once your `.well-known` file or DNS TXT record is live, comment **`/verify`** on this issue.",
            "",
            "*Note: Every verified submission opens a Pull Request held for manual maintainer review (nothing auto-merges into `main`).*",
        ]
    )
    return "\n".join(lines)


def apply_catalog_and_owners_update(
    catalog_path: Path,
    owners_path: Path,
    entry: dict,
    *,
    root_domain: str,
    verification_method: str,
    verified_secondary: list[str],
    unverified_third_party: list[str],
    issue_number: int,
    submitted_by: str,
) -> tuple[bool, dict | None, int]:
    """Update data/catalog.json and registry/owners.json. Returns (is_update, prev_owner, new_revision)."""
    with open(catalog_path, "r", encoding="utf-8") as fh:
        catalog = json.load(fh)

    entries: list[dict] = list(catalog.get("entries", []))
    target_id = entry["id"]
    is_update = False
    new_entries: list[dict] = []
    for existing in entries:
        if isinstance(existing, dict) and existing.get("id") == target_id:
            new_entries.append(entry)
            is_update = True
        else:
            new_entries.append(existing)
    if not is_update:
        new_entries.append(entry)

    new_revision = int(catalog.get("revision", 1)) + 1
    updated_catalog = vc.sort_catalog_entries(
        {
            "catalog_version": 1,
            "revision": new_revision,
            "entries": new_entries,
        }
    )

    if owners_path.exists():
        with open(owners_path, "r", encoding="utf-8") as fh:
            owners_doc = json.load(fh)
    else:
        owners_doc = {"schema_version": 1, "owners": {}}

    owners_map: dict = dict(owners_doc.get("owners", {}))
    prev_owner = owners_map.get(target_id)
    owners_map[target_id] = {
        "verified_domain": root_domain,
        "verification_method": verification_method,
        "verified_secondary_domains": sorted(set(verified_secondary)),
        "unverified_third_party_ingest_domains": sorted(set(unverified_third_party)),
        "issue_number": issue_number,
        "submitted_by": submitted_by,
        "verified_at_utc": datetime.now(timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ"),
    }
    updated_owners = {
        "schema_version": 1,
        "owners": dict(sorted(owners_map.items(), key=lambda kv: kv[0])),
    }

    with open(catalog_path, "w", encoding="utf-8") as fh:
        fh.write(vc.format_catalog_json(updated_catalog))

    owners_path.parent.mkdir(parents=True, exist_ok=True)
    with open(owners_path, "w", encoding="utf-8") as fh:
        fh.write(json.dumps(updated_owners, indent=2, ensure_ascii=False) + "\n")

    return is_update, prev_owner, new_revision


def validate_against_existing_catalog(
    entry: dict,
    catalog_path: Path,
    upstream_names: set[str],
    owners_path: Path | None = None,
) -> tuple[list[str], list[str]]:
    """Return (hard_errors, review_warnings)."""
    errors = vc.validate_entry(
        entry,
        prefix="submission",
        upstream_names=upstream_names,
        check_domain_binding=True,
    )
    if errors:
        return errors, []

    with open(catalog_path, "r", encoding="utf-8") as fh:
        catalog = json.load(fh)

    warnings: list[str] = []
    target_id = entry["id"]
    target_name = entry["service"]["name"].strip()
    target_name_lower = target_name.lower()

    existing_other_names: set[str] = set()
    for item in catalog.get("entries", []):
        if not isinstance(item, dict):
            continue
        other_id = item.get("id")
        other_name = str(item.get("service", {}).get("name", "")).strip()
        if other_id == target_id:
            if item == entry:
                errors.append(
                    f"Submission for '{target_id}' has no changes compared to the existing catalog entry"
                )
            continue
        if other_name:
            existing_other_names.add(other_name)
            if other_name.lower() == target_name_lower:
                errors.append(
                    f"service.name '{target_name}' is already used by existing entry '{other_id}'"
                )

    root_domain = vc.extract_root_domain(urllib.parse.urlparse(entry["website"]).hostname) or ""

    if owners_path and owners_path.exists():
        with open(owners_path, "r", encoding="utf-8") as fh:
            owners_doc = json.load(fh)
        existing_owner = (owners_doc.get("owners") or {}).get(target_id)
        if isinstance(existing_owner, dict):
            locked_domain = str(existing_owner.get("verified_domain", "")).strip().lower()
            if locked_domain and root_domain and locked_domain != root_domain:
                errors.append(
                    f"Entry '{target_id}' is bound to verified domain '{locked_domain}' (got '{root_domain}'). "
                    "Domain transfers require direct maintainer review."
                )

    similar_upstream = vc.find_similar_names(target_name, upstream_names)
    if similar_upstream:
        warnings.append(
            f"Service name `{sanitize_inline(target_name)}` is similar to upstream OBS service(s): "
            + ", ".join(f"`{sanitize_inline(n)}`" for n in similar_upstream)
        )

    similar_catalog = vc.find_similar_names(target_name, existing_other_names)
    if similar_catalog:
        warnings.append(
            f"Service name `{sanitize_inline(target_name)}` is similar to existing catalog service(s): "
            + ", ".join(f"`{sanitize_inline(n)}`" for n in similar_catalog)
        )

    domain_label = root_domain.split(".")[0] if root_domain else ""
    norm_name = vc.normalize_service_name(target_name)
    norm_label = re.sub(r"[^a-z0-9]+", "", domain_label.lower())
    if norm_name and norm_label and norm_name != norm_label and norm_label not in norm_name and norm_name not in norm_label:
        warnings.append(
            f"Service name `{sanitize_inline(target_name)}` does not closely match website domain label `{sanitize_inline(domain_label)}` -- verify brand authenticity carefully."
        )

    _, secondary_roots, ip_hosts = collect_ingest_domains(entry, root_domain)
    if len(secondary_roots) > MAX_SECONDARY_DOMAINS:
        errors.append(
            f"Too many distinct secondary ingest domains ({len(secondary_roots)}; max {MAX_SECONDARY_DOMAINS})"
        )
    if ip_hosts:
        warnings.append(
            "Ingest server list includes raw IP literal(s): "
            + ", ".join(f"`{ip}`" for ip in ip_hosts)
        )

    return errors, warnings


def build_pr_body(
    *,
    issue_number: int,
    submitted_by: str,
    entry: dict,
    is_update: bool,
    prev_owner: dict | None,
    primary_result: dict,
    covered_hosts: list[str],
    verified_secondary: list[dict],
    unverified_third_party: list[str],
    rdap_info: dict,
    dns_checks: list[dict],
    warnings: list[str],
    new_revision: int,
) -> str:
    kind = "Update to existing service" if is_update else "New official service"
    service_id = sanitize_inline(entry["id"])
    service_name = sanitize_inline(entry["service"]["name"])
    root_domain = primary_result["domain"]

    review_flags: list[str] = list(warnings)
    if unverified_third_party:
        review_flags.append(
            "**Unverified third-party ingest domain(s):** "
            + ", ".join(f"`{d}`" for d in unverified_third_party)
            + " (verify these match the platform's public docs)"
        )
    if rdap_info.get("young"):
        review_flags.append(
            f"**Young domain:** `{root_domain}` is only {rdap_info.get('age_days')} days old (< {MIN_MATURE_DOMAIN_DAYS} days)"
        )
    if prev_owner:
        prev_domain = prev_owner.get("verified_domain")
        if prev_domain and prev_domain != root_domain:
            review_flags.append(
                f"**Verified root domain changed:** `{prev_domain}` -> `{root_domain}`"
            )
        prev_allowed = set(
            [prev_domain]
            + list(prev_owner.get("verified_secondary_domains") or [])
            + list(prev_owner.get("unverified_third_party_ingest_domains") or [])
        )
        new_ingest_domains = (
            {root_domain}
            | {r["domain"] for r in verified_secondary}
            | set(unverified_third_party)
        )
        added_domains = sorted(d for d in new_ingest_domains if d and d not in prev_allowed)
        if added_domains:
            review_flags.append(
                "**New ingest root domain(s) added compared to previous approval:** "
                + ", ".join(f"`{d}`" for d in added_domains)
            )

    failed_dns = [c for c in dns_checks if not c["ok"]]
    if failed_dns:
        review_flags.append(
            "**Ingest DNS resolution issue(s):** "
            + ", ".join(f"`{c['host']}` ({sanitize_inline(c['detail'], 80)})" for c in failed_dns)
        )

    lines = [
        f"Closes #{issue_number}",
        "",
        "## Manual Review Report",
        "",
        "> **Manual approval required:** StreamRoster never auto-merges catalog changes.",
        "",
        f"- **Submission type:** {kind}",
        f"- **Service ID / Name:** `{service_id}` / `{service_name}`",
        f"- **Catalog revision:** `{new_revision}`",
        f"- **Submitted by:** `@{sanitize_inline(submitted_by)}`",
        f"- **Primary verified domain:** `{root_domain}` ({primary_result['detail']})",
        f"- **Domain age (RDAP):** {sanitize_inline(rdap_info.get('summary', 'Unknown'), 120)}",
        f"- **Website / Docs:** `{sanitize_inline(entry['website'], 200)}` / `{sanitize_inline(entry['verified_docs'], 200)}`",
        "",
        "### Ingest Domain Verification",
    ]

    if covered_hosts:
        lines.append(
            f"- **Covered by `{root_domain}`:** " + ", ".join(f"`{h}`" for h in covered_hosts)
        )
    for sec in verified_secondary:
        lines.append(f"- **Verified secondary domain `{sec['domain']}`:** {sec['detail']}")
    for third in unverified_third_party:
        lines.append(
            f"- **Unverified third-party ingest domain `{third}`:** No `.well-known` or `_streamroster` TXT (expected for shared cloud providers like AWS IVS; confirm manually against `verified_docs`)"
        )

    lines.extend(["", "### Ingest DNS Resolution Check"])
    for c in dns_checks:
        icon = "PASS" if c["ok"] else "WARN"
        lines.append(f"- `{icon}` `{c['host']}`: {sanitize_inline(c['detail'], 100)}")

    if review_flags:
        lines.extend(["", "### Flags Requiring Extra Attention"])
        for flag in review_flags:
            lines.append(f"- {flag}")
    else:
        lines.extend(["", "### Flags Requiring Extra Attention", "- None"])

    lines.extend(
        [
            "",
            "### Maintainer Checklist",
            "- [ ] Confirmed verified domain represents the genuine brand/operator (not an impersonator)",
            "- [ ] Confirmed `verified_docs` publicly lists the submitted ingest host(s)",
            "- [ ] Reviewed `data/catalog.json` diff and `registry/owners.json` audit entry",
        ]
    )
    return "\n".join(lines)


class GitHubClient:
    def __init__(self, repo: str, token: str):
        self.repo = repo
        self.token = token

    def _request(self, method: str, path: str, body: dict | None = None) -> object:
        url = f"https://api.github.com/repos/{self.repo}{path}"
        data = json.dumps(body).encode("utf-8") if body is not None else None
        req = urllib.request.Request(
            url,
            data=data,
            method=method,
            headers={
                "Authorization": f"Bearer {self.token}",
                "Accept": "application/vnd.github+json",
                "X-GitHub-Api-Version": "2022-11-28",
                "User-Agent": "streamroster-verifier/1.0",
                "Content-Type": "application/json",
            },
        )
        with urllib.request.urlopen(req, timeout=20) as resp:
            raw = resp.read().decode("utf-8")
            return json.loads(raw) if raw else {}

    def list_issue_comments(self, issue_number: int) -> list[dict]:
        comments: list[dict] = []
        page = 1
        while page <= 10:
            batch = self._request("GET", f"/issues/{issue_number}/comments?per_page=100&page={page}")
            if not isinstance(batch, list) or not batch:
                break
            comments.extend(batch)
            if len(batch) < 100:
                break
            page += 1
        return comments

    def post_issue_comment(self, issue_number: int, body: str) -> None:
        self._request("POST", f"/issues/{issue_number}/comments", {"body": body})


def handle_github_event(
    event_name: str,
    event_path: Path,
    catalog_path: Path,
    owners_path: Path,
    output_meta_path: Path,
) -> int:
    with open(event_path, "r", encoding="utf-8") as fh:
        event = json.load(fh)

    issue = event.get("issue")
    if not isinstance(issue, dict) or "pull_request" in issue:
        print("Ignoring non-issue event.")
        return 0

    labels = {str(lbl.get("name", "")).lower() for lbl in issue.get("labels") or [] if isinstance(lbl, dict)}
    if "service-submission" not in labels:
        print("Issue does not have 'service-submission' label; skipping.")
        return 0

    issue_number = int(issue["number"])
    issue_author = str(issue.get("user", {}).get("login", ""))
    issue_body = str(issue.get("body") or "")

    repo = os.environ.get("GITHUB_REPOSITORY", "")
    gh_token = os.environ.get("GITHUB_TOKEN", "")
    if not repo or not gh_token:
        print("ERROR: GITHUB_REPOSITORY and GITHUB_TOKEN must be set.", file=sys.stderr)
        return 1

    gh = GitHubClient(repo, gh_token)

    if event_name == "issue_comment":
        comment = event.get("comment") or {}
        comment_user = comment.get("user") or {}
        if comment_user.get("type") == "Bot":
            print("Ignoring bot comment.")
            return 0
        cmd = str(comment.get("body") or "").strip().lower()
        if not (cmd == "/verify" or cmd.startswith("/verify ") or cmd.startswith("/verify\n")):
            print("Comment is not a /verify command; skipping.")
            return 0

        commenter = str(comment_user.get("login", ""))
        assoc = str(comment.get("author_association", "")).upper()
        if commenter != issue_author and assoc not in MAINTAINER_ASSOCIATIONS:
            gh.post_issue_comment(
                issue_number,
                "Only the issue author or repository maintainers can run `/verify` on this submission.",
            )
            return 0

    entry, _sub_type, parse_err = extract_entry_from_issue_body(issue_body)
    if parse_err or entry is None:
        gh.post_issue_comment(
            issue_number,
            "### Format check failed\n\n"
            f"- {parse_err}\n\n"
            "Edit the issue description above to fix the JSON and I will re-check it automatically.",
        )
        return 0

    try:
        upstream_names = vc.fetch_upstream_names()
    except Exception as exc:
        gh.post_issue_comment(
            issue_number,
            f"Could not fetch upstream OBS `services.json` for anti-shadowing check: `{exc}`. Please try again shortly.",
        )
        return 1

    errors, warnings = validate_against_existing_catalog(
        entry, catalog_path, upstream_names, owners_path=owners_path
    )
    if errors:
        bullet_errors = "\n".join(f"- `{sanitize_inline(e, 240)}`" for e in errors)
        gh.post_issue_comment(
            issue_number,
            "### Format and policy check failed\n\n"
            f"{bullet_errors}\n\n"
            "Edit the issue description above to fix these issues and I will re-check it automatically.",
        )
        return 0

    root_domain = vc.extract_root_domain(urllib.parse.urlparse(entry["website"]).hostname)
    assert root_domain is not None  # Already guaranteed by validate_entry(check_domain_binding=True)

    covered_hosts, secondary_roots, _ip_hosts = collect_ingest_domains(entry, root_domain)
    comments = gh.list_issue_comments(issue_number)
    existing_challenge = extract_bot_challenge(comments)

    if event_name == "issues":
        if (
            existing_challenge
            and existing_challenge["id"] == entry["id"]
            and existing_challenge["root_domain"] == root_domain
        ):
            gh.post_issue_comment(
                issue_number,
                f"Updated JSON passed format checks. Your existing challenge token for `{root_domain}` is still active -- comment **`/verify`** when ready.",
            )
            return 0

        token = secrets.token_hex(16)
        gh.post_issue_comment(
            issue_number,
            format_challenge_comment(entry, root_domain, token, secondary_roots, warnings),
        )
        return 0

    # Handle /verify comment
    if (
        not existing_challenge
        or existing_challenge["id"] != entry["id"]
        or existing_challenge["root_domain"] != root_domain
    ):
        token = secrets.token_hex(16)
        gh.post_issue_comment(
            issue_number,
            "No matching active challenge token was found for the current service `id` and root domain. Issuing a fresh challenge:\n\n"
            + format_challenge_comment(entry, root_domain, token, secondary_roots, warnings),
        )
        return 0

    expected_token = existing_challenge["token"]
    primary_result = verify_domain_ownership(root_domain, entry["id"], expected_token)
    if not primary_result["verified"]:
        gh.post_issue_comment(
            issue_number,
            "\n".join(
                [
                    f"### Verification failed for `{root_domain}`",
                    "",
                    f"- **`.well-known` check:** `{sanitize_inline(primary_result.get('well_known_error', ''), 240)}`",
                    f"- **DNS TXT check:** `{sanitize_inline(primary_result.get('dns_txt_error', ''), 240)}`",
                    "",
                    "Wait a moment for DNS/HTTPS propagation and comment **`/verify`** again.",
                ]
            ),
        )
        return 0

    verified_secondary: list[dict] = []
    unverified_third_party: list[str] = []
    for sec in secondary_roots[:MAX_SECONDARY_DOMAINS]:
        sec_res = verify_domain_ownership(sec, entry["id"], expected_token)
        if sec_res["verified"]:
            verified_secondary.append(sec_res)
        else:
            unverified_third_party.append(sec)

    rdap_info = query_rdap_domain_age(root_domain)
    dns_checks = check_ingest_dns_resolution(entry)

    is_update, prev_owner, new_revision = apply_catalog_and_owners_update(
        catalog_path,
        owners_path,
        entry,
        root_domain=root_domain,
        verification_method=primary_result["method"],
        verified_secondary=[r["domain"] for r in verified_secondary],
        unverified_third_party=unverified_third_party,
        issue_number=issue_number,
        submitted_by=issue_author,
    )

    final_errors = vc.validate(
        str(catalog_path),
        check_upstream=True,
        check_format=True,
        check_domain_binding=True,
    )
    if final_errors:
        gh.post_issue_comment(
            issue_number,
            "Internal validation failed after applying catalog update:\n"
            + "\n".join(f"- `{sanitize_inline(e, 240)}`" for e in final_errors),
        )
        return 1

    action_word = "Update" if is_update else "Add"
    branch_name = f"catalog-submission/issue-{issue_number}"
    pr_title = f"Catalog: {action_word} {sanitize_inline(entry['service']['name'], 60)} ({sanitize_inline(entry['id'], 48)})"
    pr_body = build_pr_body(
        issue_number=issue_number,
        submitted_by=issue_author,
        entry=entry,
        is_update=is_update,
        prev_owner=prev_owner,
        primary_result=primary_result,
        covered_hosts=covered_hosts,
        verified_secondary=verified_secondary,
        unverified_third_party=unverified_third_party,
        rdap_info=rdap_info,
        dns_checks=dns_checks,
        warnings=warnings,
        new_revision=new_revision,
    )

    meta = {
        "ready_for_pr": True,
        "issue_number": issue_number,
        "branch_name": branch_name,
        "pr_title": pr_title,
        "pr_body": pr_body,
        "commit_message": f"{pr_title} (#{issue_number})",
        "verified_domain": root_domain,
        "verification_method": primary_result["method"],
    }
    output_meta_path.parent.mkdir(parents=True, exist_ok=True)
    with open(output_meta_path, "w", encoding="utf-8") as fh:
        json.dump(meta, fh, indent=2)

    print(f"Verified {root_domain} ({primary_result['method']}) and prepared PR metadata at {output_meta_path}.")
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(description="StreamRoster official submission verifier")
    sub = parser.add_subparsers(dest="cmd", required=True)

    p_event = sub.add_parser("handle-event", help="Handle a GitHub Actions issues or issue_comment event")
    p_event.add_argument("--event-name", required=True)
    p_event.add_argument("--event-path", required=True)
    p_event.add_argument("--catalog", default="data/catalog.json")
    p_event.add_argument("--owners", default="registry/owners.json")
    p_event.add_argument("--output-meta", default="pr_metadata.json")

    p_check = sub.add_parser("check-domain", help="Manually test .well-known / DNS TXT verification for a domain")
    p_check.add_argument("--domain", required=True)
    p_check.add_argument("--id", required=True)
    p_check.add_argument("--token", required=True)

    args = parser.parse_args()
    if args.cmd == "handle-event":
        return handle_github_event(
            event_name=args.event_name,
            event_path=Path(args.event_path),
            catalog_path=Path(args.catalog),
            owners_path=Path(args.owners),
            output_meta_path=Path(args.output_meta),
        )

    result = verify_domain_ownership(args.domain, args.id, args.token)
    print(json.dumps(result, indent=2))
    return 0 if result["verified"] else 1


if __name__ == "__main__":
    raise SystemExit(main())
