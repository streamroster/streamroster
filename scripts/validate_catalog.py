#!/usr/bin/env python3
"""Validate data/catalog.json against StreamRoster's schema and security rules.

Usage:
    python3 scripts/validate_catalog.py data/catalog.json
    python3 scripts/validate_catalog.py data/catalog.json --check-upstream
"""

import argparse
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
DOMAIN_RE = re.compile(
    r"^[a-z0-9]([a-z0-9-]{0,61}[a-z0-9])?(\.[a-z0-9]([a-z0-9-]{0,61}[a-z0-9])?)+$"
)


def is_public_host(host: str | None) -> bool:
    if not host:
        return False
    h = host.strip().lower()
    if h == "localhost" or h.endswith((".localhost", ".local", ".internal")):
        return False
    try:
        ip = ipaddress.ip_address(h)
        return ip.is_global
    except ValueError:
        return bool(DOMAIN_RE.match(h))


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


def validate(catalog_path: str, check_upstream: bool) -> list[str]:
    errors: list[str] = []

    try:
        with open(catalog_path, "r", encoding="utf-8") as fh:
            root = json.load(fh)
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

    upstream_names: set[str] = set()
    if check_upstream:
        try:
            upstream_names = fetch_upstream_names()
        except Exception as exc:
            errors.append(f"Failed to fetch upstream services.json for conflict check: {exc}")

    seen_ids: set[str] = set()
    seen_names: set[str] = set()

    for idx, entry in enumerate(entries):
        prefix = f"entries[{idx}]"
        if not isinstance(entry, dict):
            errors.append(f"{prefix}: must be an object")
            continue

        eid = entry.get("id")
        if not isinstance(eid, str) or not ID_RE.match(eid):
            errors.append(f"{prefix}: id '{eid}' must match {ID_RE.pattern}")
        elif eid in seen_ids:
            errors.append(f"{prefix}: duplicate id '{eid}'")
        else:
            seen_ids.add(eid)

        if not isinstance(entry.get("category"), str) or not entry["category"].strip():
            errors.append(f"{prefix}: category must be a non-empty string")
        if not isinstance(entry.get("maintainer"), str) or not entry["maintainer"].strip():
            errors.append(f"{prefix}: maintainer must be a non-empty string (official operator)")
        if not isinstance(entry.get("description"), str) or not entry["description"].strip():
            errors.append(f"{prefix}: description must be a non-empty string")
        website = entry.get("website")
        if not isinstance(website, str) or not is_valid_https(website):
            errors.append(f"{prefix}: website must be a valid https:// URL")
        verified_docs = entry.get("verified_docs")
        if not isinstance(verified_docs, str) or not is_valid_https(verified_docs):
            errors.append(f"{prefix}: verified_docs must be a valid https:// URL")

        svc = entry.get("service")
        if not isinstance(svc, dict):
            errors.append(f"{prefix}: service must be an object")
            continue

        unknown_keys = set(svc.keys()) - ALLOWED_SERVICE_KEYS
        if unknown_keys:
            errors.append(f"{prefix}: disallowed service keys: {sorted(unknown_keys)}")

        if "common" in svc:
            errors.append(f"{prefix}: service must not set 'common' (controlled by user opt-in)")

        name = svc.get("name")
        if not isinstance(name, str) or not name.strip():
            errors.append(f"{prefix}: service.name must be a non-empty string")
        else:
            lname = name.strip().lower()
            if lname in seen_names:
                errors.append(f"{prefix}: duplicate service.name '{name}'")
            seen_names.add(lname)
            if check_upstream and lname in upstream_names:
                errors.append(
                    f"{prefix}: service.name '{name}' conflicts with an existing official built-in service"
                )

        for key in HTTPS_KEYS:
            if key in svc:
                val = svc[key]
                if not isinstance(val, str) or not is_valid_https(val):
                    errors.append(f"{prefix}: service.{key} must be a valid https:// URL")

        servers = svc.get("servers")
        if not isinstance(servers, list) or len(servers) == 0:
            errors.append(f"{prefix}: service.servers must be a non-empty array")
        else:
            for s_idx, srv in enumerate(servers):
                if not isinstance(srv, dict):
                    errors.append(f"{prefix}.servers[{s_idx}]: must be an object")
                    continue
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

        if "supported video codecs" in svc:
            codecs = svc["supported video codecs"]
            if not isinstance(codecs, list) or not codecs:
                errors.append(f"{prefix}: supported video codecs must be a non-empty array")
            else:
                bad = [c for c in codecs if c not in ALLOWED_CODECS]
                if bad:
                    errors.append(f"{prefix}: unsupported codecs {bad}")

    return errors


def main() -> int:
    parser = argparse.ArgumentParser(description="Validate StreamRoster catalog.json")
    parser.add_argument("catalog", help="Path to catalog.json")
    parser.add_argument(
        "--check-upstream",
        action="store_true",
        help="Verify no catalog entry shadows an existing official upstream service",
    )
    args = parser.parse_args()

    errors = validate(args.catalog, args.check_upstream)
    if errors:
        for err in errors:
            print(f"ERROR: {err}", file=sys.stderr)
        return 1

    print(f"OK: {args.catalog} passed validation.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
