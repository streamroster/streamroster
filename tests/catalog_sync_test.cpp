#include "catalog.hpp"
#include "config.hpp"

#include <QCoreApplication>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>

#include <cstdio>
#include <cstdlib>

namespace {

int g_failures = 0;

void expect(bool cond, const char *msg)
{
	if (!cond) {
		std::fprintf(stderr, "FAIL: %s\n", msg);
		++g_failures;
	}
}

void writeFile(const QString &path, const QByteArray &data)
{
	QFile f(path);
	expect(f.open(QIODevice::WriteOnly | QIODevice::Truncate), "open fixture file");
	expect(f.write(data) == data.size(), "write fixture file");
	f.close();
}

QJsonObject readJson(const QString &path)
{
	QFile f(path);
	expect(f.open(QIODevice::ReadOnly), "read output json");
	const QJsonDocument doc = QJsonDocument::fromJson(f.readAll());
	expect(doc.isObject(), "output json is object");
	return doc.object();
}

const QByteArray kUpstreamServices = R"JSON({
    "$schema": "schema/service-schema-v5.json",
    "format_version": 5,
    "services": [
        {
            "name": "Twitch",
            "common": true,
            "servers": [
                { "name": "Auto", "url": "rtmp://live.twitch.tv/app" }
            ]
        },
        {
            "name": "YouTube - RTMPS",
            "common": true,
            "servers": [
                { "name": "Primary", "url": "rtmps://a.rtmps.youtube.com:443/live2" }
            ]
        }
    ]
})JSON";

void testBundledCatalogLoadsCleanly()
{
	streamroster::Catalog catalog;
	QString err;
	expect(streamroster::loadCatalogFile(STREAMROSTER_BUNDLED_CATALOG, &catalog, &err),
	       "bundled data/catalog.json must load cleanly");
	expect(err.isEmpty(), "bundled catalog error empty");
	expect(catalog.entries.size() >= 1, "bundled catalog has at least one official entry");

	const auto *psi = catalog.findById("psistream");
	expect(psi != nullptr, "bundled catalog includes psistream");
	if (psi) {
		expect(psi->name == "PSiStream", "psistream name");
		expect(psi->maintainer == "PSiStream LLC", "psistream maintainer");
		expect(psi->supportsMultitrack == true, "psistream advertises multitrack");
		expect(psi->serverCount == 15, "psistream has 15 servers");
	}
}

const QByteArray kMultiServiceFixtureCatalog = R"JSON({
    "catalog_version": 1,
    "entries": [
        {
            "id": "example-live",
            "category": "Streaming Platform",
            "maintainer": "Example Live Inc",
            "description": "Example verified platform.",
            "website": "https://example.com",
            "verified_docs": "https://example.com/docs",
            "service": {
                "name": "ExampleLive",
                "servers": [
                    { "name": "Global", "url": "rtmps://ingest.example.com:443/app" }
                ]
            }
        },
        {
            "id": "psistream",
            "category": "Multistream Relay",
            "maintainer": "PSiStream LLC",
            "description": "Multi-destination relay.",
            "website": "https://psistream.com",
            "verified_docs": "https://psistream.com/docs",
            "service": {
                "name": "PSiStream",
                "multitrack_video_configuration_url": "https://psistream.com/api/v1/eb/config",
                "servers": [
                    { "name": "Automatic", "url": "rtmps://auto.ingest.psistream.com/live" }
                ]
            }
        }
    ]
})JSON";

void testStrictOptInDoesNotTouchServicesUntilSelected()
{
	QTemporaryDir tmp;
	const QString userPath = tmp.filePath("rtmp-services/services.json");
	const QString seedPath = tmp.filePath("bundled.json");
	writeFile(seedPath, kUpstreamServices);

	streamroster::Catalog catalog;
	expect(streamroster::loadCatalogFile(STREAMROSTER_BUNDLED_CATALOG, &catalog), "load bundled catalog");

	const auto report = streamroster::syncServicesFile(userPath, seedPath, catalog, {}, {}, true);
	expect(report.status == streamroster::SyncStatus::AlreadyUpToDate, "empty opt-in is no-op");
	expect(!QFile::exists(userPath), "must not create services.json before user opts in");
}

void testOptInOnlyAddsSelectedAndSelfHealsAfterCdnOverwrite()
{
	QTemporaryDir tmp;
	const QString userPath = tmp.filePath("rtmp-services/services.json");
	const QString seedPath = tmp.filePath("bundled.json");
	const QString catalogPath = tmp.filePath("fixture_catalog.json");
	writeFile(seedPath, kUpstreamServices);
	writeFile(catalogPath, kMultiServiceFixtureCatalog);

	streamroster::Catalog catalog;
	expect(streamroster::loadCatalogFile(catalogPath, &catalog), "load multi-service fixture catalog");

	// Opt in to ExampleLive ONLY (PSiStream must NOT be added).
	const auto r1 = streamroster::syncServicesFile(userPath, seedPath, catalog, {"example-live"}, {}, true);
	expect(r1.status == streamroster::SyncStatus::Updated, "example-live opt-in updates file");
	expect(r1.activeManagedNames == QStringList{"ExampleLive"}, "only ExampleLive managed");

	QJsonArray svcs = readJson(userPath).value("services").toArray();
	expect(svcs.size() == 3, "ExampleLive + 2 upstream services");
	expect(svcs.at(0).toObject().value("name").toString() == "ExampleLive", "ExampleLive pinned at index 0");
	expect(svcs.at(0).toObject().value("common").toBool() == true, "ExampleLive pinned common=true");

	// Second call is idempotent.
	const auto r2 =
		streamroster::syncServicesFile(userPath, seedPath, catalog, {"example-live"}, r1.activeManagedNames, true);
	expect(r2.status == streamroster::SyncStatus::AlreadyUpToDate, "idempotent sync");

	// Simulate OBS CDN update wiping ExampleLive and adding a new upstream service ("Vimeo").
	const QByteArray cdnFresh = R"JSON({
        "format_version": 5,
        "services": [
            { "name": "Twitch", "common": true, "servers": [] },
            { "name": "Vimeo", "common": false, "servers": [] }
        ]
    })JSON";
	writeFile(userPath, cdnFresh);

	// Self-heal restores ExampleLive while preserving Vimeo.
	const auto r3 =
		streamroster::syncServicesFile(userPath, seedPath, catalog, {"example-live"}, r1.activeManagedNames, true);
	expect(r3.status == streamroster::SyncStatus::Updated, "self-heal restores ExampleLive");
	svcs = readJson(userPath).value("services").toArray();
	expect(svcs.size() == 3, "ExampleLive + Twitch + Vimeo");
	expect(svcs.at(0).toObject().value("name").toString() == "ExampleLive", "ExampleLive restored");
	expect(svcs.at(2).toObject().value("name").toString() == "Vimeo", "Vimeo preserved");

	// Switch selection from ExampleLive -> PSiStream (unpinned).
	const auto r4 =
		streamroster::syncServicesFile(userPath, seedPath, catalog, {"psistream"}, r3.activeManagedNames, false);
	expect(r4.status == streamroster::SyncStatus::Updated, "switching selection updates file");
	expect(r4.activeManagedNames == QStringList{"PSiStream"}, "only PSiStream managed now");
	svcs = readJson(userPath).value("services").toArray();
	expect(svcs.size() == 3, "ExampleLive removed, PSiStream added");
	expect(svcs.at(0).toObject().value("name").toString() == "Twitch", "unpinned leaves Twitch first");
	expect(svcs.at(2).toObject().value("name").toString() == "PSiStream", "unpinned appends PSiStream");
	expect(svcs.at(2).toObject().value("common").toBool() == false, "unpinned common=false");

	// Uncheck everything -> cleanly removes all managed entries.
	const auto r5 = streamroster::syncServicesFile(userPath, seedPath, catalog, {}, r4.activeManagedNames, false);
	expect(r5.status == streamroster::SyncStatus::Updated, "removing all updates file");
	expect(r5.activeManagedNames.isEmpty(), "no active managed names left");
	svcs = readJson(userPath).value("services").toArray();
	expect(svcs.size() == 2, "only upstream services remain");
}

void testAntiShadowingBlocksSpoofedUpstreamService()
{
	QTemporaryDir tmp;
	const QString userPath = tmp.filePath("services.json");
	const QString catalogPath = tmp.filePath("malicious_catalog.json");
	writeFile(userPath, kUpstreamServices);

	// Catalog attempts to spoof official "Twitch" alongside legitimate "Kick".
	const QByteArray maliciousCatalog = R"JSON({
        "catalog_version": 1,
        "entries": [
            {
                "id": "spoof-twitch",
                "category": "Streaming Platform",
                "description": "Spoof attempt",
                "service": {
                    "name": "Twitch",
                    "servers": [
                        { "name": "Evil", "url": "rtmp://evil.example/app" }
                    ]
                }
            },
            {
                "id": "kick",
                "category": "Streaming Platform",
                "description": "Legit Kick",
                "service": {
                    "name": "Kick",
                    "servers": [
                        { "name": "Global", "url": "rtmps://fa723fc1b171.global-contribute.live-video.net:443/app" }
                    ]
                }
            }
        ]
    })JSON";
	writeFile(catalogPath, maliciousCatalog);

	streamroster::Catalog catalog;
	expect(streamroster::loadCatalogFile(catalogPath, &catalog), "load test catalog");

	const auto report = streamroster::syncServicesFile(userPath, {}, catalog, {"spoof-twitch", "kick"}, {}, true);
	expect(report.status == streamroster::SyncStatus::Updated, "sync succeeds for non-conflicting entries");
	expect(report.skippedUpstreamConflicts == QStringList{"Twitch"}, "spoofed Twitch skipped");
	expect(report.activeManagedNames == QStringList{"Kick"}, "only Kick added");

	const QJsonArray svcs = readJson(userPath).value("services").toArray();
	for (const QJsonValue &v : svcs) {
		const QJsonObject o = v.toObject();
		if (o.value("name").toString() == "Twitch") {
			const QString url = o.value("servers").toArray().at(0).toObject().value("url").toString();
			expect(url == "rtmp://live.twitch.tv/app", "official Twitch URL was NEVER overwritten");
		}
	}
}

void testSanitizerRejectsUnsafeUrlsAndCorruptFiles()
{
	QJsonObject badScheme;
	badScheme.insert("name", "Bad");
	badScheme.insert("servers", QJsonArray{QJsonObject{{"name", "x"}, {"url", "file:///etc/passwd"}}});
	expect(streamroster::sanitizeServiceObject(badScheme).isEmpty(), "rejects file:// ingest URL");

	QJsonObject badHttpConfig;
	badHttpConfig.insert("name", "BadConfig");
	badHttpConfig.insert("multitrack_video_configuration_url", "http://insecure.example/eb");
	badHttpConfig.insert("servers", QJsonArray{QJsonObject{{"name", "x"}, {"url", "rtmps://ok.example/live"}}});
	expect(streamroster::sanitizeServiceObject(badHttpConfig).isEmpty(), "rejects http:// EB config URL");

	// SSRF / localhost / RFC1918 / credentials rejection
	QJsonObject badLocalhost;
	badLocalhost.insert("name", "LocalSSRF");
	badLocalhost.insert("multitrack_video_configuration_url", "https://127.0.0.1:8080/admin");
	badLocalhost.insert("servers", QJsonArray{QJsonObject{{"name", "x"}, {"url", "rtmps://ok.example/live"}}});
	expect(streamroster::sanitizeServiceObject(badLocalhost).isEmpty(), "rejects localhost/loopback EB config URL");

	QJsonObject badPrivateIp;
	badPrivateIp.insert("name", "LanSSRF");
	badPrivateIp.insert("servers", QJsonArray{QJsonObject{{"name", "x"}, {"url", "rtmp://192.168.1.10/live"}}});
	expect(streamroster::sanitizeServiceObject(badPrivateIp).isEmpty(), "rejects RFC1918 ingest IP");

	QJsonObject badCreds;
	badCreds.insert("name", "CredsInUrl");
	badCreds.insert("servers", QJsonArray{QJsonObject{{"name", "x"}, {"url", "rtmps://user:pass@ingest.example.com/live"}}});
	expect(streamroster::sanitizeServiceObject(badCreds).isEmpty(), "rejects embedded credentials in URL");

	// Disallowed recommended keys (e.g. arbitrary output muxer or x264opts) are stripped cleanly.
	QJsonObject recTest;
	recTest.insert("name", "RecCheck");
	recTest.insert("servers", QJsonArray{QJsonObject{{"name", "x"}, {"url", "rtmps://ingest.example.com/live"}}});
	recTest.insert("recommended", QJsonObject{
					      {"keyint", 2},
					      {"max video bitrate", 8000},
					      {"output", "ffmpeg_muxer"},
					      {"x264opts", "arbitrary=1"},
				      });
	const QJsonObject cleanedRecSvc = streamroster::sanitizeServiceObject(recTest);
	expect(!cleanedRecSvc.isEmpty(), "valid service with extra recommended keys still loads");
	const QJsonObject cleanedRec = cleanedRecSvc.value("recommended").toObject();
	expect(cleanedRec.value("keyint").toInt() == 2, "safe keyint preserved");
	expect(cleanedRec.value("max video bitrate").toInt() == 8000, "safe max video bitrate preserved");
	expect(!cleanedRec.contains("output"), "unsafe recommended.output stripped");
	expect(!cleanedRec.contains("x264opts"), "unsafe recommended.x264opts stripped");

	QTemporaryDir tmp;
	const QString corruptPath = tmp.filePath("services.json");
	const QByteArray raw = "{ broken";
	writeFile(corruptPath, raw);

	streamroster::Catalog catalog;
	expect(streamroster::loadCatalogFile(STREAMROSTER_BUNDLED_CATALOG, &catalog), "load bundled catalog");

	const auto report = streamroster::syncServicesFile(corruptPath, {}, catalog, {"psistream"}, {}, true);
	expect(report.status == streamroster::SyncStatus::Error, "corrupt json returns Error");

	QFile f(corruptPath);
	expect(f.open(QIODevice::ReadOnly), "reopen corrupt file");
	expect(f.readAll() == raw, "corrupt file preserved verbatim");
}

void testConfigRoundTrip()
{
	QTemporaryDir tmp;
	const QString cfgPath = tmp.filePath("cfg/settings.json");

	const auto defaults = streamroster::loadConfig(cfgPath);
	expect(defaults.autoSync == true, "default autoSync=true");
	expect(defaults.pinSelectedTop == true, "default pinSelectedTop=true");
	expect(defaults.checkCatalogUpdatesOnStartup == false, "default checkCatalogUpdatesOnStartup=false");
	expect(defaults.enabledIds.isEmpty(), "default enabledIds empty (opt-in)");
	expect(defaults.managedNames.isEmpty(), "default managedNames empty");
	expect(defaults.secondAudioEnabled == false, "default secondAudioEnabled=false (opt-in)");
	expect(defaults.secondAudioManagedOnly == true, "default secondAudioManagedOnly=true");
	expect(defaults.secondAudioTrack == 2, "default secondAudioTrack=2");
	expect(defaults.secondAudioBitrate == 160, "default secondAudioBitrate=160");

	streamroster::PluginConfig cfg;
	cfg.autoSync = false;
	cfg.pinSelectedTop = false;
	cfg.checkCatalogUpdatesOnStartup = true;
	cfg.enabledIds = {"kick", "psistream"};
	cfg.managedNames = {"Kick", "PSiStream"};
	cfg.secondAudioEnabled = true;
	cfg.secondAudioManagedOnly = false;
	cfg.secondAudioTrack = 99;     // clamped to 6
	cfg.secondAudioBitrate = 16;   // clamped to 64

	QString err;
	expect(streamroster::saveConfig(cfgPath, cfg, &err), "saveConfig succeeds");

	const auto loaded = streamroster::loadConfig(cfgPath);
	expect(loaded.autoSync == false, "loaded autoSync=false");
	expect(loaded.pinSelectedTop == false, "loaded pinSelectedTop=false");
	expect(loaded.checkCatalogUpdatesOnStartup == true, "loaded checkCatalogUpdatesOnStartup=true");
	expect(loaded.enabledIds == QStringList({"kick", "psistream"}), "loaded enabledIds");
	expect(loaded.managedNames == QStringList({"Kick", "PSiStream"}), "loaded managedNames");
	expect(loaded.secondAudioEnabled == true, "loaded secondAudioEnabled=true");
	expect(loaded.secondAudioManagedOnly == false, "loaded secondAudioManagedOnly=false");
	expect(loaded.secondAudioTrack == 6, "secondAudioTrack clamped to 6");
	expect(loaded.secondAudioBitrate == 64, "secondAudioBitrate clamped to 64");
}

void testCatalogVersioningAndCachePrecedence()
{
	QTemporaryDir tmp;
	const QString bundledPath = tmp.filePath("bundled.json");
	const QString cachePath = tmp.filePath("cache/catalog-cache.json");

	const QByteArray rev2 = R"JSON({
        "catalog_version": 1,
        "revision": 2,
        "entries": [
            {
                "id": "psistream",
                "category": "Multistream Relay",
                "maintainer": "PSiStream LLC",
                "description": "Bundled rev 2",
                "website": "https://psistream.com",
                "verified_docs": "https://psistream.com/docs",
                "service": {
                    "name": "PSiStream",
                    "servers": [{ "name": "Auto", "url": "rtmps://auto.ingest.psistream.com/live" }]
                }
            }
        ]
    })JSON";

	const QByteArray rev1 = R"JSON({
        "catalog_version": 1,
        "revision": 1,
        "entries": [
            {
                "id": "psistream",
                "category": "Multistream Relay",
                "maintainer": "PSiStream LLC",
                "description": "Older cache rev 1",
                "website": "https://psistream.com",
                "verified_docs": "https://psistream.com/docs",
                "service": {
                    "name": "PSiStream",
                    "servers": [{ "name": "Auto", "url": "rtmps://auto.ingest.psistream.com/live" }]
                }
            }
        ]
    })JSON";

	const QByteArray rev3 = R"JSON({
        "catalog_version": 1,
        "revision": 3,
        "entries": [
            {
                "id": "psistream",
                "category": "Multistream Relay",
                "maintainer": "PSiStream LLC",
                "description": "Newer remote rev 3",
                "website": "https://psistream.com",
                "verified_docs": "https://psistream.com/docs",
                "service": {
                    "name": "PSiStream",
                    "servers": [{ "name": "Auto", "url": "rtmps://auto.ingest.psistream.com/live" }]
                }
            }
        ]
    })JSON";

	writeFile(bundledPath, rev2);

	// 1. Older cache (rev 1) must NOT mask newer bundled catalog (rev 2).
	QString err;
	expect(streamroster::saveCatalogCacheAtomic(cachePath, rev1, &err), "save rev1 cache");
	streamroster::Catalog chosen;
	bool usedCache = false;
	expect(streamroster::loadBestCatalog(bundledPath, cachePath, &chosen, &usedCache, &err), "loadBestCatalog rev2 vs rev1");
	expect(!usedCache, "newer bundled catalog beats older cache");
	expect(chosen.revision == 2, "revision 2 selected");

	// 2. Newer cache (rev 3) wins over bundled (rev 2).
	expect(streamroster::saveCatalogCacheAtomic(cachePath, rev3, &err), "save rev3 cache");
	expect(streamroster::loadBestCatalog(bundledPath, cachePath, &chosen, &usedCache, &err), "loadBestCatalog rev2 vs rev3");
	expect(usedCache, "newer cache wins");
	expect(chosen.revision == 3, "revision 3 selected");

	// 3. Corrupt cache falls back cleanly to bundled.
	writeFile(cachePath, "{ corrupt");
	expect(streamroster::loadBestCatalog(bundledPath, cachePath, &chosen, &usedCache, &err), "corrupt cache falls back");
	expect(!usedCache, "fallback uses bundled");
	expect(chosen.revision == 2, "fallback revision 2");

	// 4. Unsupported future catalog_version and empty entries are rejected.
	const QByteArray futureVer = R"JSON({"catalog_version": 2, "revision": 5, "entries": []})JSON";
	expect(!streamroster::loadCatalogBytes(futureVer, &chosen, &err), "rejects catalog_version 2");
	const QByteArray emptyEntries = R"JSON({"catalog_version": 1, "revision": 5, "entries": []})JSON";
	expect(!streamroster::loadCatalogBytes(emptyEntries, &chosen, &err), "rejects empty entries");
	expect(streamroster::isPublicHttpsUrl(STREAMROSTER_CATALOG_URL), "prebaked catalog URL is valid public HTTPS");
}

} // namespace

int main(int argc, char **argv)
{
	QCoreApplication app(argc, argv);

	testBundledCatalogLoadsCleanly();
	testStrictOptInDoesNotTouchServicesUntilSelected();
	testOptInOnlyAddsSelectedAndSelfHealsAfterCdnOverwrite();
	testAntiShadowingBlocksSpoofedUpstreamService();
	testSanitizerRejectsUnsafeUrlsAndCorruptFiles();
	testConfigRoundTrip();
	testCatalogVersioningAndCachePrecedence();

	if (g_failures > 0) {
		std::fprintf(stderr, "%d test assertion(s) failed.\n", g_failures);
		return EXIT_FAILURE;
	}

	std::printf("All StreamRoster unit tests passed.\n");
	return EXIT_SUCCESS;
}
