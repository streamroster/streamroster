#!/usr/bin/env python3
"""Unit tests for StreamRoster catalog validation and official submission verification."""

import json
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

REPO_ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(REPO_ROOT / "scripts"))

import validate_catalog as vc
import verify_submission as vs


def make_sample_entry(
    *,
    eid: str = "example-live",
    name: str = "Example Live",
    website: str = "https://example.com",
    verified_docs: str = "https://docs.example.com/rtmp",
    stream_key_link: str = "https://dashboard.example.com/keys",
    servers: list[dict] | None = None,
) -> dict:
    if servers is None:
        servers = [
            {
                "name": "Automatic (Recommended)",
                "url": "rtmps://ingest.example.com/live",
            }
        ]
    return {
        "id": eid,
        "category": "Live Streaming Platform",
        "maintainer": "Example Corp",
        "description": "Official Example Live RTMP/RTMPS ingest.",
        "website": website,
        "verified_docs": verified_docs,
        "service": {
            "name": name,
            "more_info_link": verified_docs,
            "stream_key_link": stream_key_link,
            "servers": servers,
            "recommended": {"keyint": 2},
            "supported video codecs": ["h264"],
        },
    }


class ValidateCatalogTests(unittest.TestCase):
    def test_is_public_ip_rejects_private_and_metadata(self) -> None:
        for bad in (
            "127.0.0.1",
            "10.0.0.5",
            "172.16.0.1",
            "192.168.1.1",
            "169.254.169.254",
            "100.64.0.1",
            "0.0.0.0",
            "::1",
            "fc00::1",
            "fe80::1",
            "::ffff:127.0.0.1",
            "::ffff:169.254.169.254",
        ):
            self.assertFalse(vc.is_public_ip(bad), f"Expected non-public IP: {bad}")

        for good in ("1.1.1.1", "8.8.8.8", "93.184.216.34", "2606:4700:4700::1111"):
            self.assertTrue(vc.is_public_ip(good), f"Expected public IP: {good}")

    def test_extract_root_domain(self) -> None:
        self.assertEqual(vc.extract_root_domain("psistream.com"), "psistream.com")
        self.assertEqual(vc.extract_root_domain("us-east.ingest.psistream.com"), "psistream.com")
        self.assertEqual(
            vc.extract_root_domain("fa723fc1b171.global-contribute.live-video.net"),
            "live-video.net",
        )
        self.assertEqual(vc.extract_root_domain("docs.example.co.uk"), "example.co.uk")
        self.assertEqual(vc.extract_root_domain("myproj.github.io"), "myproj.github.io")
        self.assertIsNone(vc.extract_root_domain("github.io"))
        self.assertIsNone(vc.extract_root_domain("1.1.1.1"))
        self.assertIsNone(vc.extract_root_domain("localhost"))

    def test_domain_binding_rejects_mismatched_web_links(self) -> None:
        entry = make_sample_entry(
            website="https://fake-kick.com",
            verified_docs="https://help.kick.com/rtmp",
            stream_key_link="https://kick.com/dashboard",
        )
        errors = vc.validate_entry(entry, check_domain_binding=True)
        self.assertTrue(any("verified_docs" in e for e in errors))
        self.assertTrue(any("stream_key_link" in e for e in errors))

    def test_domain_binding_allows_subdomains_and_third_party_ingest(self) -> None:
        entry = make_sample_entry(
            eid="kick",
            name="Kick",
            website="https://kick.com",
            verified_docs="https://help.kick.com/en/articles/stream",
            stream_key_link="https://dashboard.kick.com/settings/stream",
            servers=[
                {
                    "name": "Global",
                    "url": "rtmps://fa723fc1b171.global-contribute.live-video.net/app",
                }
            ],
        )
        errors = vc.validate_entry(entry, check_domain_binding=True)
        self.assertEqual(errors, [])

    def test_validate_entry_rejects_common_and_bad_recommended(self) -> None:
        entry = make_sample_entry()
        entry["service"]["common"] = True
        entry["service"]["recommended"]["keyint"] = 99
        entry["extra_key"] = "nope"
        errors = vc.validate_entry(entry)
        self.assertTrue(any("common" in e for e in errors))
        self.assertTrue(any("keyint" in e for e in errors))
        self.assertTrue(any("disallowed entry keys" in e for e in errors))

    def test_find_similar_names(self) -> None:
        upstream = {"twitch", "youtube - rtmps", "restream.io"}
        self.assertIn("twitch", vc.find_similar_names("Twitch Official", upstream))
        self.assertIn("youtube - rtmps", vc.find_similar_names("YouTube Live", upstream))
        self.assertEqual(vc.find_similar_names("PSiStream", upstream), [])

    def test_check_format_detects_unsorted_catalog(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            p = Path(tmp) / "catalog.json"
            doc = {
                "catalog_version": 1,
                "revision": 1,
                "entries": [
                    make_sample_entry(eid="zeta", name="Zeta"),
                    make_sample_entry(eid="alpha", name="Alpha"),
                ],
            }
            p.write_text(json.dumps(doc, indent=2) + "\n", encoding="utf-8")
            errors = vc.validate(str(p), check_upstream=False, check_format=True)
            self.assertTrue(any("not canonically formatted" in e for e in errors))

            p.write_text(vc.format_catalog_json(vc.sort_catalog_entries(doc)), encoding="utf-8")
            self.assertEqual(vc.validate(str(p), check_upstream=False, check_format=True), [])


class VerifySubmissionTests(unittest.TestCase):
    def test_extract_entry_from_issue_body(self) -> None:
        entry = make_sample_entry()
        body = (
            "### Submission Type\n\nNew official service\n\n"
            "### Service Entry JSON\n\n```json\n"
            + json.dumps(entry, indent=2)
            + "\n```\n\n### Notes (Optional)\n\nTested live.\n"
        )
        parsed, sub_type, err = vs.extract_entry_from_issue_body(body)
        self.assertIsNone(err)
        self.assertEqual(sub_type, "New official service")
        self.assertEqual(parsed, entry)

        parsed_bad, _, err_bad = vs.extract_entry_from_issue_body("### Service Entry JSON\n\n{not json")
        self.assertIsNone(parsed_bad)
        self.assertIsNotNone(err_bad)

    def test_collect_ingest_domains_classifies_properly(self) -> None:
        entry = make_sample_entry(
            website="https://kick.com",
            verified_docs="https://help.kick.com/rtmp",
            stream_key_link="https://kick.com/dashboard",
            servers=[
                {"name": "Own", "url": "rtmps://ingest.kick.com/app"},
                {"name": "Own CDN", "url": "rtmps://eu.kickcdn.net/app"},
                {
                    "name": "AWS IVS",
                    "url": "rtmps://fa723fc1b171.global-contribute.live-video.net/app",
                },
            ],
        )
        covered, secondary, ips = vs.collect_ingest_domains(entry, "kick.com")
        self.assertEqual(covered, ["ingest.kick.com"])
        self.assertEqual(secondary, ["kickcdn.net", "live-video.net"])
        self.assertEqual(ips, [])

    def test_well_known_payload_check(self) -> None:
        ok, _ = vs.check_well_known_payload(
            {"version": 1, "id": "psistream", "token": "abc1234567890def"},
            "psistream",
            "abc1234567890def",
        )
        self.assertTrue(ok)

        ok_arr, _ = vs.check_well_known_payload(
            {"version": 1, "id": "psistream", "tokens": ["old", "abc1234567890def"]},
            "psistream",
            "abc1234567890def",
        )
        self.assertTrue(ok_arr)

        bad_tok, _ = vs.check_well_known_payload(
            {"version": 1, "id": "psistream", "token": "wrong"},
            "psistream",
            "abc1234567890def",
        )
        self.assertFalse(bad_tok)

        bad_id, _ = vs.check_well_known_payload(
            {"version": 1, "id": "other", "token": "abc1234567890def"},
            "psistream",
            "abc1234567890def",
        )
        self.assertFalse(bad_id)

    def test_dns_txt_unquote_and_match(self) -> None:
        raw_multi = '"v=sr1; id=example-live; " "token=0123456789abcdef0123456789abcdef"'
        unquoted = vs.unquote_dns_txt(raw_multi)
        self.assertEqual(unquoted, "v=sr1; id=example-live; token=0123456789abcdef0123456789abcdef")

        ok, _ = vs.check_txt_records(
            [unquoted], "example-live", "0123456789abcdef0123456789abcdef"
        )
        self.assertTrue(ok)

        bad, _ = vs.check_txt_records(
            ["v=sr1; id=example-live; token=wrong"],
            "example-live",
            "0123456789abcdef0123456789abcdef",
        )
        self.assertFalse(bad)

    def test_redirect_policy(self) -> None:
        self.assertTrue(vs.is_allowed_well_known_redirect("example.com", "www.example.com"))
        self.assertTrue(vs.is_allowed_well_known_redirect("www.example.com", "example.com"))
        self.assertFalse(vs.is_allowed_well_known_redirect("example.com", "evil.com"))
        self.assertFalse(vs.is_allowed_well_known_redirect("example.com", "sub.example.com"))

    def test_extract_bot_challenge_ignores_forged_user_comments(self) -> None:
        real_marker = vs.make_challenge_marker("example-live", "example.com", "real_token_123456")
        forged_marker = vs.make_challenge_marker("example-live", "example.com", "forged_token_9999")
        comments = [
            {
                "user": {"login": "github-actions[bot]", "type": "Bot"},
                "body": f"{real_marker}\nPlease verify.",
            },
            {
                "user": {"login": "attacker", "type": "User"},
                "body": f"{forged_marker}\nFake marker!",
            },
        ]
        extracted = vs.extract_bot_challenge(comments)
        self.assertIsNotNone(extracted)
        self.assertEqual(extracted["token"], "real_token_123456")

    def test_validate_against_existing_catalog_blocks_domain_hijack_and_noop(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            cat_path = Path(tmp) / "catalog.json"
            owners_path = Path(tmp) / "owners.json"
            existing = make_sample_entry(
                eid="psistream",
                name="PSiStream",
                website="https://psistream.com",
                verified_docs="https://psistream.com/docs",
                stream_key_link="https://psistream.com/dashboard",
                servers=[{"name": "Auto", "url": "rtmps://auto.ingest.psistream.com/live"}],
            )
            cat_path.write_text(
                vc.format_catalog_json(
                    {"catalog_version": 1, "revision": 1, "entries": [existing]}
                ),
                encoding="utf-8",
            )
            owners_path.write_text(
                json.dumps(
                    {
                        "schema_version": 1,
                        "owners": {"psistream": {"verified_domain": "psistream.com"}},
                    }
                ),
                encoding="utf-8",
            )

            # Domain hijack attempt against existing id
            hijack = make_sample_entry(
                eid="psistream",
                name="PSiStream",
                website="https://evil-psistream.com",
                verified_docs="https://evil-psistream.com/docs",
                stream_key_link="https://evil-psistream.com/keys",
                servers=[{"name": "Evil", "url": "rtmps://evil-psistream.com/live"}],
            )
            errs, _ = vs.validate_against_existing_catalog(
                hijack, cat_path, set(), owners_path=owners_path
            )
            self.assertTrue(any("bound to verified domain 'psistream.com'" in e for e in errs))

            # Identical no-op update rejected
            noop_errs, _ = vs.validate_against_existing_catalog(
                existing, cat_path, set(), owners_path=owners_path
            )
            self.assertTrue(any("no changes" in e for e in noop_errs))

            # Brand mismatch warning
            spoof_brand = make_sample_entry(
                eid="kick",
                name="Kick",
                website="https://totally-unrelated.com",
                verified_docs="https://totally-unrelated.com/docs",
                stream_key_link="https://totally-unrelated.com/keys",
                servers=[{"name": "Ingest", "url": "rtmps://ingest.totally-unrelated.com/live"}],
            )
            spoof_errs, spoof_warns = vs.validate_against_existing_catalog(
                spoof_brand, cat_path, set(), owners_path=owners_path
            )
            self.assertEqual(spoof_errs, [])
            self.assertTrue(any("does not closely match website domain label" in w for w in spoof_warns))

    def test_end_to_end_handle_event_issue_and_verify(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            tmp_path = Path(tmp)
            cat_path = tmp_path / "catalog.json"
            owners_path = tmp_path / "owners.json"
            meta_path = tmp_path / "pr_metadata.json"

            psistream_entry = make_sample_entry(
                eid="psistream",
                name="PSiStream",
                website="https://psistream.com",
                verified_docs="https://psistream.com/docs",
                stream_key_link="https://psistream.com/dashboard",
                servers=[{"name": "Auto", "url": "rtmps://auto.ingest.psistream.com/live"}],
            )
            cat_path.write_text(
                vc.format_catalog_json(
                    {"catalog_version": 1, "revision": 1, "entries": [psistream_entry]}
                ),
                encoding="utf-8",
            )
            owners_path.write_text(
                json.dumps(
                    {
                        "schema_version": 1,
                        "owners": {"psistream": {"verified_domain": "psistream.com"}},
                    }
                ),
                encoding="utf-8",
            )

            submitted = make_sample_entry(
                eid="acme-stream",
                name="Acme Stream",
                website="https://acme.tv",
                verified_docs="https://help.acme.tv/rtmp",
                stream_key_link="https://dashboard.acme.tv/stream",
                servers=[
                    {"name": "Own", "url": "rtmps://ingest.acme.tv/live"},
                    {"name": "AWS IVS", "url": "rtmps://abc123.global-contribute.live-video.net/app"},
                ],
            )
            issue_body = (
                "### Submission Type\n\nNew official service\n\n"
                "### Service Entry JSON\n\n```json\n"
                + json.dumps(submitted, indent=2)
                + "\n```\n"
            )

            posted_comments: list[dict] = []

            class FakeGH:
                def __init__(self, repo: str, token: str):
                    pass

                def list_issue_comments(self, issue_number: int) -> list[dict]:
                    return list(posted_comments)

                def post_issue_comment(self, issue_number: int, body: str) -> None:
                    posted_comments.append(
                        {
                            "user": {"login": "github-actions[bot]", "type": "Bot"},
                            "body": body,
                        }
                    )

            open_event = tmp_path / "open.json"
            open_event.write_text(
                json.dumps(
                    {
                        "issue": {
                            "number": 42,
                            "user": {"login": "acme-ops"},
                            "labels": [{"name": "service-submission"}],
                            "body": issue_body,
                        }
                    }
                ),
                encoding="utf-8",
            )

            env = {"GITHUB_REPOSITORY": "streamroster/streamroster", "GITHUB_TOKEN": "test-token"}
            with mock.patch.dict("os.environ", env, clear=False), \
                 mock.patch.object(vs, "GitHubClient", FakeGH), \
                 mock.patch.object(vc, "fetch_upstream_names", return_value={"twitch", "youtube - rtmps"}):
                rc = vs.handle_github_event("issues", open_event, cat_path, owners_path, meta_path)
                self.assertEqual(rc, 0)
                self.assertEqual(len(posted_comments), 1)
                self.assertIn("streamroster-challenge:", posted_comments[0]["body"])
                self.assertFalse(meta_path.exists())

                # Unauthorized user trying /verify must be rejected
                bad_comment_event = tmp_path / "bad_comment.json"
                bad_comment_event.write_text(
                    json.dumps(
                        {
                            "issue": {
                                "number": 42,
                                "user": {"login": "acme-ops"},
                                "labels": [{"name": "service-submission"}],
                                "body": issue_body,
                            },
                            "comment": {
                                "body": "/verify",
                                "author_association": "NONE",
                                "user": {"login": "random-stranger", "type": "User"},
                            },
                        }
                    ),
                    encoding="utf-8",
                )
                rc_bad = vs.handle_github_event(
                    "issue_comment", bad_comment_event, cat_path, owners_path, meta_path
                )
                self.assertEqual(rc_bad, 0)
                self.assertFalse(meta_path.exists())
                self.assertIn("Only the issue author", posted_comments[-1]["body"])

                # Issue author comments /verify; acme.tv verifies via .well-known, live-video.net does not
                verify_event = tmp_path / "verify.json"
                verify_event.write_text(
                    json.dumps(
                        {
                            "issue": {
                                "number": 42,
                                "user": {"login": "acme-ops"},
                                "labels": [{"name": "service-submission"}],
                                "body": issue_body,
                            },
                            "comment": {
                                "body": "/verify",
                                "author_association": "NONE",
                                "user": {"login": "acme-ops", "type": "User"},
                            },
                        }
                    ),
                    encoding="utf-8",
                )

                def fake_verify(domain: str, eid: str, token: str) -> dict:
                    if domain == "acme.tv":
                        return {
                            "verified": True,
                            "method": "well-known",
                            "domain": "acme.tv",
                            "detail": "Verified via https://acme.tv/.well-known/streamroster.json",
                        }
                    return {
                        "verified": False,
                        "method": None,
                        "domain": domain,
                        "well_known_error": "HTTP 404",
                        "dns_txt_error": "No TXT records found",
                    }

                with mock.patch.object(vs, "verify_domain_ownership", side_effect=fake_verify), \
                     mock.patch.object(
                         vs,
                         "query_rdap_domain_age",
                         return_value={"ok": True, "age_days": 500, "young": False, "summary": "500 days"},
                     ), \
                     mock.patch.object(
                         vs,
                         "check_ingest_dns_resolution",
                         return_value=[{"host": "ingest.acme.tv", "ok": True, "detail": "Resolved 1 public IP(s)"}],
                     ):
                    rc_ok = vs.handle_github_event(
                        "issue_comment", verify_event, cat_path, owners_path, meta_path
                    )
                    self.assertEqual(rc_ok, 0)

            self.assertTrue(meta_path.exists())
            meta = json.loads(meta_path.read_text(encoding="utf-8"))
            self.assertTrue(meta["ready_for_pr"])
            self.assertEqual(meta["branch_name"], "catalog-submission/issue-42")
            self.assertIn("Unverified third-party ingest domain(s)", meta["pr_body"])
            self.assertIn("live-video.net", meta["pr_body"])
            self.assertIn("Manual approval required", meta["pr_body"])

            updated_cat = json.loads(cat_path.read_text(encoding="utf-8"))
            self.assertEqual(updated_cat["revision"], 2)
            self.assertEqual([e["id"] for e in updated_cat["entries"]], ["acme-stream", "psistream"])

            updated_owners = json.loads(owners_path.read_text(encoding="utf-8"))
            self.assertEqual(updated_owners["owners"]["acme-stream"]["verified_domain"], "acme.tv")
            self.assertEqual(
                updated_owners["owners"]["acme-stream"]["unverified_third_party_ingest_domains"],
                ["live-video.net"],
            )


if __name__ == "__main__":
    unittest.main()
