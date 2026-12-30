#!/usr/bin/env python3
"""Validate data/catalog.json against StreamRoster's schema and security rules.

Usage:
    python3 scripts/validate_catalog.py data/catalog.json
    python3 scripts/validate_catalog.py data/catalog.json --check-upstream
    python3 scripts/validate_catalog.py data/catalog.json --check-upstream --check-format
"""

import argparse
import difflib
import ipaddress
import json
import re
import sys
import urllib.request
from urllib.parse import urlparse

UPSTREAM_SERVICES_URL = (
    "https://raw.githubusercontent.com/obsproject/obs-studio/master/"
    "plugins/rtmp-services/data/services.json"
)

ID_RE = re.compile(r"^[a-z0-9][a-z0-9-]{1,47}$")
ALLOWED_ENTRY_KEYS = {
    "id",
    "category",
    "maintainer",
    "description",
    "website",
    "verified_docs",
    "service",
}
ALLOWED_SERVICE_KEYS = {
    "name",
    "more_info_link",
    "stream_key_link",
    "multitrack_video_configuration_url",
    "multitrack_video_name",
    "multitrack_video_learn_more_link",
    "protocol",
    "servers",
    "recommended",
    "supported video codecs",
}
ALLOWED_SERVER_KEYS = {"name", "url"}
ALLOWED_PROTOCOLS = {"RTMP", "RTMPS", "HLS"}
HTTPS_KEYS = {
    "more_info_link",
    "stream_key_link",
    "multitrack_video_configuration_url",
    "multitrack_video_learn_more_link",
}
ALLOWED_INGEST_SCHEMES = {"rtmp", "rtmps", "https"}
ALLOWED_CODECS = {"h264", "hevc", "av1"}
ALLOWED_RECOMMENDED_KEYS = {
    "keyint",
    "max video bitrate",
    "max audio bitrate",
    "max fps",
    "bframes",
    "profile",
    "supported resolutions",
}
RECOMMENDED_INT_RANGES = {
    "keyint": (1, 10),
    "max video bitrate": (100, 100000),
    "max audio bitrate": (32, 512),
    "max fps": (1, 240),
    "bframes": (0, 8),
}
ALLOWED_PROFILES = {"baseline", "main", "high"}
RESOLUTION_RE = re.compile(r"^[0-9]{3,5}x[0-9]{3,5}$")
DOMAIN_RE = re.compile(
    r"^[a-z0-9]([a-z0-9-]{0,61}[a-z0-9])?(\.[a-z0-9]([a-z0-9-]{0,61}[a-z0-9])?)+$"
)

# Common multi-part public suffixes and shared hosting platforms so
# extract_root_domain() never collapses e.g. foo.co.uk -> co.uk or foo.github.io -> github.io.
TWO_PART_PUBLIC_SUFFIXES = {
    "ac.uk",
    "co.id",
    "co.il",
    "co.in",
    "co.jp",
    "co.ke",
    "co.kr",
    "co.nz",
    "co.th",
    "co.uk",
    "co.za",
    "com.ar",
    "com.au",
    "com.bd",
    "com.br",
    "com.cn",
    "com.co",
    "com.eg",
    "com.es",
    "com.hk",
    "com.mx",
    "com.my",
    "com.ng",
    "com.pe",
    "com.ph",
    "com.pk",
    "com.pl",
    "com.sa",
    "com.sg",
    "com.tr",
    "com.tw",
    "com.ua",
    "com.vn",
    "edu.au",
    "gov.uk",
    "ne.jp",
    "net.au",
    "net.br",
    "or.jp",
    "org.au",
    "org.br",
    "org.uk",
    # Shared hosting platforms (each tenant subdomain is its own root).
    "appspot.com",
    "azurewebsites.net",
    "cloudfront.net",
    "firebaseapp.com",
    "github.io",
    "gitlab.io",
    "herokuapp.com",
    "netlify.app",
    "pages.dev",
    "vercel.app",
    "web.app",
    "workers.dev",
}

NAME_NOISE_TOKENS = {
    "official",
    "live",
    "stream",
    "streaming",
    "tv",
    "pro",
    "hd",
    "beta",
    "global",
    "ingest",
    "rtmp",
    "rtmps",
    "com",
    "net",
    "org",
    "io",
}


def is_public_ip(ip_str: str) -> bool:
    try:
        ip = ipaddress.ip_address(ip_str)
    except ValueError:
        return False
    if isinstance(ip, ipaddress.IPv6Address) and ip.ipv4_mapped is not None:
        ip = ip.ipv4_mapped
    if not ip.is_global or ip.is_multicast or ip.is_private or ip.is_loopback or ip.is_link_local or ip.is_unspecified:
        return False
    if isinstance(ip, ipaddress.IPv4Address):
        # Reject CGNAT (100.64.0.0/10) explicitly across all Python versions.
        if ip in ipaddress.IPv4Network("100.64.0.0/10"):
            return False
    return True


def is_ip_literal(host: str) -> bool:
    try:
        ipaddress.ip_address(host.strip().lower())
        return True
    except ValueError:
        return False


def is_public_host(host: str | None) -> bool:
    if not host:
        return False
    h = host.strip().lower().rstrip(".")
    if not h or h == "localhost" or h.endswith((".localhost", ".local", ".internal")):
        return False
    if is_ip_literal(h):
        return is_public_ip(h)
    return bool(DOMAIN_RE.match(h))


def extract_root_domain(host: str | None) -> str | None:
    """Return the registrable root domain for a public DNS hostname, or None."""
    if not host:
        return None
    h = host.strip().lower().rstrip(".")
    if not h or is_ip_literal(h) or not is_public_host(h):
        return None
    labels = h.split(".")
    if len(labels) < 2:
        return None
    if len(labels) >= 3 and ".".join(labels[-2:]) in TWO_PART_PUBLIC_SUFFIXES:
        return ".".join(labels[-3:])
    if ".".join(labels[-2:]) in TWO_PART_PUBLIC_SUFFIXES:
        return None
    return ".".join(labels[-2:])


def host_matches_root(host: str | None, root_domain: str) -> bool:
    if not host or not root_domain:
        return False
    h = host.strip().lower().rstrip(".")
    r = root_domain.strip().lower().rstrip(".")
    return h == r or h.endswith("." + r)


def is_valid_https(value: str) -> bool:
    if any(ord(c) < 0x20 or ord(c) == 0x7F for c in value):
        return False
    u = urlparse(value)
    return u.scheme == "https" and not u.username and not u.password and is_public_host(u.hostname)


def is_valid_ingest_url(value: str) -> bool:
    if any(ord(c) < 0x20 or ord(c) == 0x7F for c in value):
        return False
    u = urlparse(value)
    return (
        u.scheme in ALLOWED_INGEST_SCHEMES
        and not u.username
        and not u.password
        and is_public_host(u.hostname)
    )


def normalize_service_name(name: str) -> str:
    tokens = re.findall(r"[a-z0-9]+", name.lower())
    filtered = [t for t in tokens if t not in NAME_NOISE_TOKENS]
    return "".join(filtered) if filtered else "".join(tokens)


def find_similar_names(service_name: str, reference_names: set[str], limit: int = 5) -> list[str]:
    """Return visually or lexically similar service names for impersonation review."""
    norm_target = normalize_service_name(service_name)
    raw_target = re.sub(r"[^a-z0-9]+", "", service_name.lower())
    if not norm_target:
        return []

    matches: list[str] = []
    for ref in sorted(reference_names):
        if ref.strip().lower() == service_name.strip().lower():
            continue
        norm_ref = normalize_service_name(ref)
        raw_ref = re.sub(r"[^a-z0-9]+", "", ref.lower())
        if not norm_ref:
            continue
        is_match = False
        if norm_target == norm_ref:
            is_match = True
        elif len(norm_target) >= 4 and len(norm_ref) >= 4:
            if norm_target in norm_ref or norm_ref in norm_target:
                is_match = True
            elif difflib.SequenceMatcher(None, raw_target, raw_ref).ratio() >= 0.85:
                is_match = True
        if is_match:
            matches.append(ref)
            if len(matches) >= limit:
                break
    return matches


def fetch_upstream_names() -> set[str]:
    req = urllib.request.Request(
        UPSTREAM_SERVICES_URL, headers={"User-Agent": "streamroster-ci-validator"}
    )
    with urllib.request.urlopen(req, timeout=20) as resp:
        data = json.load(resp)
    return {
        str(s.get("name", "")).strip().lower()
        for s in data.get("services", [])
        if isinstance(s, dict) and s.get("name")
    }


def format_catalog_json(root: dict) -> str:
    return json.dumps(root, indent=2, ensure_ascii=False) + "\n"


def sort_catalog_entries(root: dict) -> dict:
    updated = dict(root)
    entries = updated.get("entries", [])
    if isinstance(entries, list):
        updated["entries"] = sorted(
            entries,
            key=lambda e: str(e.get("id", "")).lower() if isinstance(e, dict) else "",
        )
    return updated


def validate_entry(
    entry: object,
    *,
    prefix: str = "entry",
    upstream_names: set[str] | None = None,
    check_domain_binding: bool = False,
) -> list[str]:
    errors: list[str] = []
    if not isinstance(entry, dict):
        return [f"{prefix}: must be an object"]

    unknown_entry_keys = set(entry.keys()) - ALLOWED_ENTRY_KEYS
    if unknown_entry_keys:
        errors.append(f"{prefix}: disallowed entry keys: {sorted(unknown_entry_keys)}")

    eid = entry.get("id")
    if not isinstance(eid, str) or not ID_RE.match(eid):
        errors.append(f"{prefix}: id '{eid}' must match {ID_RE.pattern}")

    if not isinstance(entry.get("category"), str) or not entry["category"].strip():
        errors.append(f"{prefix}: category must be a non-empty string")
    if not isinstance(entry.get("maintainer"), str) or not entry["maintainer"].strip():
        errors.append(f"{prefix}: maintainer must be a non-empty string (official operator)")
    if not isinstance(entry.get("description"), str) or not entry["description"].strip():
        errors.append(f"{prefix}: description must be a non-empty string")

    website = entry.get("website")
    root_domain: str | None = None
    if not isinstance(website, str) or not is_valid_https(website):
        errors.append(f"{prefix}: website must be a valid https:// URL")
    else:
        w_host = urlparse(website).hostname
        root_domain = extract_root_domain(w_host)
        if check_domain_binding and root_domain is None:
            errors.append(
                f"{prefix}: website host '{w_host}' must be a public domain name (not an IP address)"
            )

    verified_docs = entry.get("verified_docs")
    if not isinstance(verified_docs, str) or not is_valid_https(verified_docs):
        errors.append(f"{prefix}: verified_docs must be a valid https:// URL")
    elif check_domain_binding and root_domain:
        vd_host = urlparse(verified_docs).hostname
        if not host_matches_root(vd_host, root_domain):
            errors.append(
                f"{prefix}: verified_docs host '{vd_host}' must belong to root domain '{root_domain}'"
            )

    svc = entry.get("service")
    if not isinstance(svc, dict):
        return errors + [f"{prefix}: service must be an object"]

    unknown_keys = set(svc.keys()) - ALLOWED_SERVICE_KEYS
    if unknown_keys:
        errors.append(f"{prefix}: disallowed service keys: {sorted(unknown_keys)}")

    if "common" in svc:
        errors.append(f"{prefix}: service must not set 'common' (controlled by user opt-in)")

    name = svc.get("name")
    if not isinstance(name, str) or not name.strip():
        errors.append(f"{prefix}: service.name must be a non-empty string")
    elif any(ord(c) < 0x20 or ord(c) == 0x7F for c in name):
        errors.append(f"{prefix}: service.name contains control characters")
    elif upstream_names is not None and name.strip().lower() in upstream_names:
        errors.append(
            f"{prefix}: service.name '{name}' conflicts with an existing official built-in service"
        )

    if "protocol" in svc:
        proto = svc["protocol"]
        if not isinstance(proto, str) or proto not in ALLOWED_PROTOCOLS:
            errors.append(
                f"{prefix}: service.protocol must be one of {sorted(ALLOWED_PROTOCOLS)}"
            )

    if "multitrack_video_name" in svc:
        mv_name = svc["multitrack_video_name"]
        if not isinstance(mv_name, str) or not mv_name.strip():
            errors.append(f"{prefix}: service.multitrack_video_name must be a non-empty string")

    for key in HTTPS_KEYS:
        if key in svc:
            val = svc[key]
            if not isinstance(val, str) or not is_valid_https(val):
                errors.append(f"{prefix}: service.{key} must be a valid https:// URL")
            elif check_domain_binding and root_domain:
                link_host = urlparse(val).hostname
                if not host_matches_root(link_host, root_domain):
                    errors.append(
                        f"{prefix}: service.{key} host '{link_host}' must belong to root domain '{root_domain}'"
                    )

    servers = svc.get("servers")
    if not isinstance(servers, list) or len(servers) == 0:
        errors.append(f"{prefix}: service.servers must be a non-empty array")
    else:
        for s_idx, srv in enumerate(servers):
            if not isinstance(srv, dict):
                errors.append(f"{prefix}.servers[{s_idx}]: must be an object")
                continue
            bad_srv_keys = set(srv.keys()) - ALLOWED_SERVER_KEYS
            if bad_srv_keys:
                errors.append(
                    f"{prefix}.servers[{s_idx}]: disallowed server keys {sorted(bad_srv_keys)}"
                )
            if not isinstance(srv.get("name"), str) or not srv["name"].strip():
                errors.append(f"{prefix}.servers[{s_idx}]: name must be non-empty")
            url = srv.get("url")
            if not isinstance(url, str) or not is_valid_ingest_url(url):
                errors.append(
                    f"{prefix}.servers[{s_idx}]: url '{url}' must be a valid rtmp://, rtmps://, or https:// URL"
                )

    if "recommended" in svc:
        rec = svc["recommended"]
        if not isinstance(rec, dict):
            errors.append(f"{prefix}: service.recommended must be an object")
        else:
            bad_rec = set(rec.keys()) - ALLOWED_RECOMMENDED_KEYS
            if bad_rec:
                errors.append(f"{prefix}: disallowed recommended keys {sorted(bad_rec)}")
            for key, (min_v, max_v) in RECOMMENDED_INT_RANGES.items():
                if key in rec:
                    val = rec[key]
                    if not isinstance(val, int) or isinstance(val, bool) or not (min_v <= val <= max_v):
                        errors.append(
                            f"{prefix}: service.recommended.{key} must be an integer between {min_v} and {max_v}"
                        )
            if "profile" in rec:
                prof = rec["profile"]
                if not isinstance(prof, str) or prof.strip().lower() not in ALLOWED_PROFILES:
                    errors.append(
                        f"{prefix}: service.recommended.profile must be one of {sorted(ALLOWED_PROFILES)}"
                    )
            if "supported resolutions" in rec:
                res_list = rec["supported resolutions"]
                if not isinstance(res_list, list) or not res_list:
                    errors.append(
                        f"{prefix}: service.recommended.supported resolutions must be a non-empty array"
                    )
                else:
                    for res in res_list:
                        if not isinstance(res, str) or not RESOLUTION_RE.match(res.strip()):
                            errors.append(
                                f"{prefix}: invalid supported resolution '{res}' (expected WxH)"
                            )

    if "supported video codecs" in svc:
        codecs = svc["supported video codecs"]
        if not isinstance(codecs, list) or not codecs:
            errors.append(f"{prefix}: supported video codecs must be a non-empty array")
        else:
            bad = [c for c in codecs if c not in ALLOWED_CODECS]
            if bad:
                errors.append(f"{prefix}: unsupported codecs {bad}")

    return errors


def validate(
    catalog_path: str,
    check_upstream: bool,
    check_format: bool = False,
    check_domain_binding: bool = False,
) -> list[str]:
    errors: list[str] = []

    try:
        with open(catalog_path, "r", encoding="utf-8") as fh:
            raw_text = fh.read()
        root = json.loads(raw_text)
    except Exception as exc:
        return [f"Could not parse {catalog_path}: {exc}"]

    if not isinstance(root, dict):
        return ["Top-level JSON value must be an object"]

    if root.get("catalog_version") != 1:
        errors.append("catalog_version must be 1")

    revision = root.get("revision")
    if not isinstance(revision, int) or isinstance(revision, bool) or revision < 1:
        errors.append("revision must be a positive integer (>= 1)")

    entries = root.get("entries")
    if not isinstance(entries, list) or len(entries) == 0:
        return errors + ["entries must be a non-empty array"]

    upstream_names: set[str] | None = None
    if check_upstream:
        try:
            upstream_names = fetch_upstream_names()
        except Exception as exc:
            errors.append(f"Failed to fetch upstream services.json for conflict check: {exc}")

    seen_ids: set[str] = set()
    seen_names: set[str] = set()

    for idx, entry in enumerate(entries):
        prefix = f"entries[{idx}]"
        entry_errors = validate_entry(
            entry,
            prefix=prefix,
            upstream_names=upstream_names,
            check_domain_binding=check_domain_binding,
        )
        errors.extend(entry_errors)

        if not isinstance(entry, dict):
            continue

        eid = entry.get("id")
        if isinstance(eid, str) and ID_RE.match(eid):
            if eid in seen_ids:
                errors.append(f"{prefix}: duplicate id '{eid}'")
            else:
                seen_ids.add(eid)

        svc = entry.get("service")
        if isinstance(svc, dict):
            name = svc.get("name")
            if isinstance(name, str) and name.strip():
                lname = name.strip().lower()
                if lname in seen_names:
                    errors.append(f"{prefix}: duplicate service.name '{name}'")
                seen_names.add(lname)

    if check_format and not errors:
        expected = format_catalog_json(sort_catalog_entries(root))
        if raw_text != expected:
            errors.append(
                f"{catalog_path}: not canonically formatted (expected 2-space indent, entries sorted by id, trailing newline)"
            )

    return errors


def main() -> int:
    parser = argparse.ArgumentParser(description="Validate StreamRoster catalog.json")
    parser.add_argument("catalog", help="Path to catalog.json")
    parser.add_argument(
        "--check-upstream",
        action="store_true",
        help="Verify no catalog entry shadows an existing official upstream service",
    )
    parser.add_argument(
        "--check-format",
        action="store_true",
        help="Verify canonical JSON formatting (2-space indent, sorted by id, trailing newline)",
    )
    parser.add_argument(
        "--check-domain-binding",
        action="store_true",
        help="Verify all HTTPS web links in each entry match its website root domain",
    )
    args = parser.parse_args()

    errors = validate(
        args.catalog,
        args.check_upstream,
        check_format=args.check_format,
        check_domain_binding=args.check_domain_binding,
    )
    if errors:
        for err in errors:
            print(f"ERROR: {err}", file=sys.stderr)
        return 1

    print(f"OK: {args.catalog} passed validation.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
