#include "catalog.hpp"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QSaveFile>
#include <QThread>
#include <QUrl>

namespace streamroster {

namespace {

constexpr qint64 kMaxServicesBytes = 16 * 1024 * 1024; // 16 MiB safety cap

bool containsControlChars(const QString &s)
{
	for (const QChar ch : s) {
		const ushort code = ch.unicode();
		if (code < 0x20 || code == 0x7F) {
			return true;
		}
	}
	return false;
}

bool isPublicRoutableHost(const QString &host)
{
	const QString h = host.trimmed().toLower();
	if (h.isEmpty() || containsControlChars(h)) {
		return false;
	}
	if (h == "localhost" || h.endsWith(".localhost") || h.endsWith(".local") || h.endsWith(".internal")) {
		return false;
	}

	QHostAddress ip;
	if (ip.setAddress(h)) {
		// Reject loopback, link-local, RFC1918, unspecified, and multicast IPs.
		if (ip.isLoopback() || ip.isLinkLocal() || ip.isNull() || ip.isMulticast() || ip.isBroadcast()) {
			return false;
		}
		if (ip.protocol() == QAbstractSocket::IPv4Protocol) {
			const quint32 v = ip.toIPv4Address();
			if ((v & 0xFF000000u) == 0x0A000000u) return false; // 10.0.0.0/8
			if ((v & 0xFFF00000u) == 0xAC100000u) return false; // 172.16.0.0/12
			if ((v & 0xFFFF0000u) == 0xC0A80000u) return false; // 192.168.0.0/16
			if ((v & 0xFFC00000u) == 0x64400000u) return false; // 100.64.0.0/10 (CGNAT)
			if ((v & 0xFF000000u) == 0x00000000u) return false; // 0.0.0.0/8
		} else if (ip.protocol() == QAbstractSocket::IPv6Protocol) {
			const Q_IPV6ADDR v6 = ip.toIPv6Address();
			if ((v6[0] & 0xFE) == 0xFC) return false; // fc00::/7 (ULA)
		}
		return true;
	}

	// Hostname must contain at least one dot and only valid DNS characters.
	static const QRegularExpression kDomainRe("^[a-z0-9]([a-z0-9-]{0,61}[a-z0-9])?(\\.[a-z0-9]([a-z0-9-]{0,61}[a-z0-9])?)+$");
	return kDomainRe.match(h).hasMatch();
}

bool isSafeHttpsUrl(const QString &raw)
{
	if (raw.isEmpty() || containsControlChars(raw)) {
		return false;
	}
	const QUrl url(raw, QUrl::StrictMode);
	return url.isValid() && url.scheme().compare("https", Qt::CaseInsensitive) == 0 &&
	       url.userInfo().isEmpty() && isPublicRoutableHost(url.host());
}

bool isSafeIngestUrl(const QString &raw)
{
	if (raw.isEmpty() || containsControlChars(raw)) {
		return false;
	}
	const QUrl url(raw, QUrl::StrictMode);
	if (!url.isValid() || !url.userInfo().isEmpty() || !isPublicRoutableHost(url.host())) {
		return false;
	}
	const QString scheme = url.scheme().toLower();
	return scheme == "rtmp" || scheme == "rtmps" || scheme == "https";
}

QJsonObject sanitizeRecommendedObject(const QJsonObject &raw)
{
	QJsonObject out;

	auto copyIntClamped = [&](const char *key, int minVal, int maxVal) {
		if (raw.contains(key) && raw.value(key).isDouble()) {
			const int v = raw.value(key).toInt(-1);
			if (v >= minVal && v <= maxVal) {
				out.insert(key, v);
			}
		}
	};

	copyIntClamped("keyint", 1, 10);
	copyIntClamped("max video bitrate", 100, 100000);
	copyIntClamped("max audio bitrate", 32, 512);
	copyIntClamped("max fps", 1, 240);
	copyIntClamped("bframes", 0, 8);

	if (raw.contains("profile") && raw.value("profile").isString()) {
		const QString p = raw.value("profile").toString().trimmed().toLower();
		if (p == "baseline" || p == "main" || p == "high") {
			out.insert("profile", p);
		}
	}

	if (raw.contains("supported resolutions") && raw.value("supported resolutions").isArray()) {
		static const QRegularExpression kResRe("^[0-9]{3,5}x[0-9]{3,5}$");
		QJsonArray resolutions;
		for (const QJsonValue &rv : raw.value("supported resolutions").toArray()) {
			const QString rs = rv.toString().trimmed();
			if (kResRe.match(rs).hasMatch()) {
				resolutions.append(rs);
			}
		}
		if (!resolutions.isEmpty()) {
			out.insert("supported resolutions", resolutions);
		}
	}

	return out;
}

bool readServicesJson(const QString &path, QJsonObject *rootOut, QString *errorOut)
{
	QFile file(path);
	if (!file.open(QIODevice::ReadOnly)) {
		if (errorOut) {
			*errorOut = QString("Could not read %1: %2").arg(path, file.errorString());
		}
		return false;
	}
	if (file.size() > kMaxServicesBytes) {
		if (errorOut) {
			*errorOut = QString("Refusing to read %1: file exceeds 16 MiB safety limit").arg(path);
		}
		return false;
	}

	QJsonParseError err;
	const QJsonDocument doc = QJsonDocument::fromJson(file.readAll(), &err);
	if (err.error != QJsonParseError::NoError || !doc.isObject()) {
		if (errorOut) {
			*errorOut = QString("Invalid JSON in %1: %2").arg(path, err.errorString());
		}
		return false;
	}

	const QJsonObject obj = doc.object();
	if (!obj.contains("services") || !obj.value("services").isArray()) {
		if (errorOut) {
			*errorOut = QString("Missing 'services' array in %1").arg(path);
		}
		return false;
	}

	*rootOut = obj;
	return true;
}

bool writeServicesJsonAtomic(const QString &path, const QJsonObject &root, QString *errorOut)
{
	const QFileInfo info(path);
	QDir dir = info.dir();
	if (!dir.exists() && !dir.mkpath(".")) {
		if (errorOut) {
			*errorOut = QString("Could not create directory %1").arg(dir.absolutePath());
		}
		return false;
	}

	const QByteArray payload = QJsonDocument(root).toJson(QJsonDocument::Indented);

	// Brief retry for transient Windows sharing locks during atomic rename.
	for (int attempt = 0; attempt < 3; ++attempt) {
		QSaveFile out(path);
		if (!out.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
			if (attempt == 2) {
				if (errorOut) {
					*errorOut = QString("Could not open %1 for writing: %2").arg(path, out.errorString());
				}
				return false;
			}
			QThread::msleep(25);
			continue;
		}

		if (out.write(payload) != payload.size()) {
			out.cancelWriting();
			if (errorOut) {
				*errorOut = QString("Failed writing %1: %2").arg(path, out.errorString());
			}
			return false;
		}

		if (out.commit()) {
			return true;
		}

		if (attempt == 2) {
			if (errorOut) {
				*errorOut = QString("Failed committing %1: %2").arg(path, out.errorString());
			}
			return false;
		}
		QThread::msleep(25);
	}

	return false;
}

QSet<QString> collectServiceLowerNames(const QString &path)
{
	QSet<QString> names;
	if (path.isEmpty() || !QFile::exists(path)) {
		return names;
	}
	QJsonObject root;
	if (!readServicesJson(path, &root, nullptr)) {
		return names;
	}
	const QJsonArray services = root.value("services").toArray();
	for (const QJsonValue &val : services) {
		if (val.isObject()) {
			const QString n = val.toObject().value("name").toString().trimmed();
			if (!n.isEmpty()) {
				names.insert(n.toLower());
			}
		}
	}
	return names;
}

} // namespace

const CatalogEntry *Catalog::findById(const QString &id) const
{
	for (const auto &entry : entries) {
		if (entry.id == id) {
			return &entry;
		}
	}
	return nullptr;
}

bool Catalog::hasSameEntries(const Catalog &other) const
{
	if (entries.size() != other.entries.size()) {
		return false;
	}
	for (int i = 0; i < entries.size(); ++i) {
		const auto &a = entries.at(i);
		const auto &b = other.entries.at(i);
		if (a.id != b.id || a.name != b.name || a.category != b.category ||
		    a.maintainer != b.maintainer || a.description != b.description ||
		    a.website != b.website || a.service != b.service) {
			return false;
		}
	}
	return true;
}

bool isPublicHttpsUrl(const QString &raw)
{
	return isSafeHttpsUrl(raw);
}

QJsonObject sanitizeServiceObject(const QJsonObject &raw, QString *errorOut)
{
	const QString name = raw.value("name").toString().trimmed();
	if (name.isEmpty() || containsControlChars(name)) {
		if (errorOut) {
			*errorOut = "Service entry missing valid 'name'";
		}
		return {};
	}

	if (!raw.contains("servers") || !raw.value("servers").isArray()) {
		if (errorOut) {
			*errorOut = QString("Service '%1' missing 'servers' array").arg(name);
		}
		return {};
	}

	QJsonArray cleanServers;
	const QJsonArray rawServers = raw.value("servers").toArray();
	for (const QJsonValue &sv : rawServers) {
		if (!sv.isObject()) {
			continue;
		}
		const QJsonObject sObj = sv.toObject();
		const QString sName = sObj.value("name").toString().trimmed();
		const QString sUrl = sObj.value("url").toString().trimmed();
		if (sName.isEmpty() || !isSafeIngestUrl(sUrl)) {
			if (errorOut) {
				*errorOut = QString("Service '%1' has invalid server entry '%2'").arg(name, sUrl);
			}
			return {};
		}
		QJsonObject cleanSrv;
		cleanSrv.insert("name", sName);
		cleanSrv.insert("url", sUrl);
		cleanServers.append(cleanSrv);
	}

	if (cleanServers.isEmpty()) {
		if (errorOut) {
			*errorOut = QString("Service '%1' has no valid servers").arg(name);
		}
		return {};
	}

	QJsonObject clean;
	clean.insert("name", name);

	// Optional HTTPS metadata links (strictly validated).
	constexpr const char *kHttpsLinkKeys[] = {
		"more_info_link",
		"stream_key_link",
		"multitrack_video_configuration_url",
		"multitrack_video_learn_more_link",
	};
	for (const char *key : kHttpsLinkKeys) {
		if (raw.contains(key)) {
			const QString val = raw.value(key).toString().trimmed();
			if (!isSafeHttpsUrl(val)) {
				if (errorOut) {
					*errorOut = QString("Service '%1' has non-HTTPS URL for '%2'").arg(name, key);
				}
				return {};
			}
			clean.insert(key, val);
		}
	}

	if (raw.contains("multitrack_video_name") && raw.value("multitrack_video_name").isString()) {
		const QString label = raw.value("multitrack_video_name").toString().trimmed();
		if (!label.isEmpty()) {
			clean.insert("multitrack_video_name", label);
		}
	}

	if (raw.contains("protocol") && raw.value("protocol").isString()) {
		const QString proto = raw.value("protocol").toString().trimmed();
		if (proto == "RTMP" || proto == "RTMPS" || proto == "HLS") {
			clean.insert("protocol", proto);
		}
	}

	clean.insert("servers", cleanServers);

	if (raw.contains("recommended") && raw.value("recommended").isObject()) {
		const QJsonObject cleanRec = sanitizeRecommendedObject(raw.value("recommended").toObject());
		if (!cleanRec.isEmpty()) {
			clean.insert("recommended", cleanRec);
		}
	}

	if (raw.contains("supported video codecs") && raw.value("supported video codecs").isArray()) {
		QJsonArray codecs;
		for (const QJsonValue &c : raw.value("supported video codecs").toArray()) {
			const QString cs = c.toString().trimmed().toLower();
			if (cs == "h264" || cs == "hevc" || cs == "av1") {
				codecs.append(cs);
			}
		}
		if (!codecs.isEmpty()) {
			clean.insert("supported video codecs", codecs);
		}
	}

	return clean;
}

bool loadCatalogBytes(const QByteArray &data, Catalog *catalogOut, QString *errorOut)
{
	if (data.size() > kMaxCatalogBytes) {
		if (errorOut) {
			*errorOut = "Refusing to load catalog: payload exceeds 2 MiB safety limit";
		}
		return false;
	}

	QJsonParseError err;
	const QJsonDocument doc = QJsonDocument::fromJson(data, &err);
	if (err.error != QJsonParseError::NoError || !doc.isObject()) {
		if (errorOut) {
			*errorOut = QString("Invalid catalog JSON: %1").arg(err.errorString());
		}
		return false;
	}

	const QJsonObject root = doc.object();
	const int version = root.value("catalog_version").toInt(0);
	if (version != 1) {
		if (errorOut) {
			*errorOut = QString("Catalog format version %1 is not supported by this version of StreamRoster")
					    .arg(version);
		}
		return false;
	}

	if (!root.contains("entries") || !root.value("entries").isArray()) {
		if (errorOut) {
			*errorOut = "Catalog JSON missing 'entries' array";
		}
		return false;
	}

	Catalog parsed;
	parsed.version = version;
	parsed.revision = std::max(1, root.value("revision").toInt(1));

	QSet<QString> seenIds;
	QSet<QString> seenNames;

	const QJsonArray arr = root.value("entries").toArray();
	for (const QJsonValue &v : arr) {
		if (!v.isObject()) {
			continue;
		}
		const QJsonObject item = v.toObject();
		const QString id = item.value("id").toString().trimmed().toLower();
		if (id.isEmpty() || seenIds.contains(id)) {
			continue;
		}

		const QJsonObject cleanService = sanitizeServiceObject(item.value("service").toObject(), nullptr);
		if (cleanService.isEmpty()) {
			continue;
		}

		const QString name = cleanService.value("name").toString();
		const QString lowerName = name.toLower();
		if (seenNames.contains(lowerName)) {
			continue;
		}

		CatalogEntry entry;
		entry.id = id;
		entry.name = name;
		entry.category = item.value("category").toString("Streaming Platform").trimmed();
		entry.maintainer = item.value("maintainer").toString().trimmed();
		entry.description = item.value("description").toString().trimmed();
		const QString web = item.value("website").toString().trimmed();
		if (isSafeHttpsUrl(web)) {
			entry.website = web;
		}
		entry.supportsMultitrack = cleanService.contains("multitrack_video_configuration_url");
		entry.serverCount = cleanService.value("servers").toArray().size();
		entry.service = cleanService;

		seenIds.insert(id);
		seenNames.insert(lowerName);
		parsed.entries.append(entry);
	}

	if (parsed.entries.isEmpty()) {
		if (errorOut) {
			*errorOut = "Catalog contains no valid service entries";
		}
		return false;
	}

	if (catalogOut) {
		*catalogOut = std::move(parsed);
	}
	return true;
}

bool loadCatalogFile(const QString &catalogPath, Catalog *catalogOut, QString *errorOut)
{
	QFile file(catalogPath);
	if (!file.open(QIODevice::ReadOnly)) {
		if (errorOut) {
			*errorOut = QString("Could not open catalog %1: %2").arg(catalogPath, file.errorString());
		}
		return false;
	}
	if (file.size() > kMaxCatalogBytes) {
		if (errorOut) {
			*errorOut = QString("Refusing to load %1: catalog exceeds 2 MiB safety limit").arg(catalogPath);
		}
		return false;
	}

	return loadCatalogBytes(file.readAll(), catalogOut, errorOut);
}

bool loadBestCatalog(const QString &bundledPath,
		     const QString &cachePath,
		     Catalog *catalogOut,
		     bool *usedCacheOut,
		     QString *errorOut)
{
	Catalog bundled;
	QString bundledErr;
	const bool bundledOk = !bundledPath.isEmpty() && loadCatalogFile(bundledPath, &bundled, &bundledErr);

	Catalog cached;
	const bool cachedOk = !cachePath.isEmpty() && QFile::exists(cachePath) && loadCatalogFile(cachePath, &cached, nullptr);

	if (cachedOk && (!bundledOk || cached.revision >= bundled.revision)) {
		if (catalogOut) {
			*catalogOut = std::move(cached);
		}
		if (usedCacheOut) {
			*usedCacheOut = true;
		}
		return true;
	}

	if (bundledOk) {
		if (catalogOut) {
			*catalogOut = std::move(bundled);
		}
		if (usedCacheOut) {
			*usedCacheOut = false;
		}
		return true;
	}

	if (usedCacheOut) {
		*usedCacheOut = false;
	}
	if (errorOut) {
		*errorOut = bundledErr.isEmpty() ? "No valid catalog file available" : bundledErr;
	}
	return false;
}

bool saveCatalogCacheAtomic(const QString &cachePath, const QByteArray &rawJson, QString *errorOut)
{
	Catalog validated;
	if (!loadCatalogBytes(rawJson, &validated, errorOut)) {
		return false;
	}

	const QFileInfo info(cachePath);
	QDir dir = info.dir();
	if (!dir.exists() && !dir.mkpath(".")) {
		if (errorOut) {
			*errorOut = QString("Could not create cache directory %1").arg(dir.absolutePath());
		}
		return false;
	}

	QSaveFile out(cachePath);
	if (!out.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
		if (errorOut) {
			*errorOut = QString("Could not open cache file %1: %2").arg(cachePath, out.errorString());
		}
		return false;
	}
	if (out.write(rawJson) != rawJson.size()) {
		out.cancelWriting();
		if (errorOut) {
			*errorOut = QString("Failed writing cache file %1: %2").arg(cachePath, out.errorString());
		}
		return false;
	}
	if (!out.commit()) {
		if (errorOut) {
			*errorOut = QString("Failed committing cache file %1: %2").arg(cachePath, out.errorString());
		}
		return false;
	}
	return true;
}

ServicesSnapshot inspectServicesFile(const QString &servicesPath,
				     const QString &bundledSeedPath,
				     const QStringList &managedNames)
{
	ServicesSnapshot snap;
	QSet<QString> managedLower;
	for (const QString &n : managedNames) {
		managedLower.insert(n.toLower());
	}

	// Official upstream services shipped inside OBS's read-only data directory.
	snap.upstreamLowerNames = collectServiceLowerNames(bundledSeedPath);

	if (!QFile::exists(servicesPath)) {
		snap.fileExists = false;
		return snap;
	}
	snap.fileExists = true;

	QJsonObject root;
	if (!readServicesJson(servicesPath, &root, &snap.error)) {
		snap.validJson = false;
		return snap;
	}
	snap.validJson = true;

	const QJsonArray services = root.value("services").toArray();
	for (const QJsonValue &val : services) {
		if (!val.isObject()) {
			continue;
		}
		const QString lower = val.toObject().value("name").toString().trimmed().toLower();
		if (lower.isEmpty()) {
			continue;
		}
		snap.installedLowerNames.insert(lower);
		if (!managedLower.contains(lower)) {
			snap.upstreamLowerNames.insert(lower);
		}
	}

	return snap;
}

SyncReport syncServicesFile(const QString &servicesPath,
			    const QString &bundledSeedPath,
			    const Catalog &catalog,
			    const QStringList &enabledIds,
			    const QStringList &previousManagedNames,
			    bool pinSelectedTop)
{
	SyncReport report;

	// Nothing selected and nothing previously managed: never touch OBS's files.
	if (enabledIds.isEmpty() && previousManagedNames.isEmpty()) {
		report.status = SyncStatus::AlreadyUpToDate;
		return report;
	}

	QString sourcePath = servicesPath;
	if (!QFile::exists(sourcePath)) {
		// If user is only clearing previously managed entries and file doesn't exist, done.
		if (enabledIds.isEmpty()) {
			report.status = SyncStatus::AlreadyUpToDate;
			return report;
		}
		if (!bundledSeedPath.isEmpty() && QFile::exists(bundledSeedPath)) {
			sourcePath = bundledSeedPath;
		} else {
			report.status = SyncStatus::Error;
			report.error = "OBS services.json not found yet; waiting for OBS rtmp-services to initialize.";
			return report;
		}
	}

	QJsonObject root;
	if (!readServicesJson(sourcePath, &root, &report.error)) {
		report.status = SyncStatus::Error;
		return report;
	}

	QSet<QString> prevManagedLower;
	for (const QString &n : previousManagedNames) {
		prevManagedLower.insert(n.toLower());
	}

	// Keep official upstream services (bundled or unmanaged) untouched.
	QSet<QString> protectedUpstreamLower = collectServiceLowerNames(bundledSeedPath);

	const QJsonArray existingServices = root.value("services").toArray();
	QJsonArray preservedServices;
	for (const QJsonValue &val : existingServices) {
		if (!val.isObject()) {
			preservedServices.append(val);
			continue;
		}
		const QString lower = val.toObject().value("name").toString().trimmed().toLower();
		const bool isBundledUpstream = protectedUpstreamLower.contains(lower);
		if (!isBundledUpstream && prevManagedLower.contains(lower)) {
			continue;
		}
		if (!lower.isEmpty()) {
			protectedUpstreamLower.insert(lower);
		}
		preservedServices.append(val);
	}

	// Collect desired entries in deterministic catalog order.
	const QSet<QString> enabledSet(enabledIds.begin(), enabledIds.end());
	QVector<QJsonObject> desiredObjects;
	for (const auto &entry : catalog.entries) {
		if (!enabledSet.contains(entry.id)) {
			continue;
		}
		const QString lower = entry.name.toLower();
		if (protectedUpstreamLower.contains(lower)) {
			report.skippedUpstreamConflicts.append(entry.name);
			continue;
		}
		QJsonObject svc = entry.service;
		svc.insert("common", pinSelectedTop);
		desiredObjects.append(svc);
		report.activeManagedNames.append(entry.name);
	}

	QJsonArray finalServices;
	if (pinSelectedTop) {
		for (const QJsonObject &obj : desiredObjects) {
			finalServices.append(obj);
		}
	}
	for (const QJsonValue &val : preservedServices) {
		finalServices.append(val);
	}
	if (!pinSelectedTop) {
		for (const QJsonObject &obj : desiredObjects) {
			finalServices.append(obj);
		}
	}

	if (sourcePath == servicesPath && finalServices == existingServices) {
		report.status = SyncStatus::AlreadyUpToDate;
		return report;
	}

	root.insert("services", finalServices);
	if (!writeServicesJsonAtomic(servicesPath, root, &report.error)) {
		report.status = SyncStatus::Error;
		return report;
	}

	report.status = SyncStatus::Updated;
	return report;
}

CatalogWatcher::CatalogWatcher(QString servicesPath, QString bundledSeedPath, QObject *parent)
	: QObject(parent),
	  m_servicesPath(std::move(servicesPath)),
	  m_bundledSeedPath(std::move(bundledSeedPath))
{
	m_debounceTimer.setSingleShot(true);
	m_debounceTimer.setInterval(450);

	connect(&m_watcher, &QFileSystemWatcher::directoryChanged, this, &CatalogWatcher::onFilesystemEvent);
	connect(&m_watcher, &QFileSystemWatcher::fileChanged, this, &CatalogWatcher::onFilesystemEvent);
	connect(&m_debounceTimer, &QTimer::timeout, this, &CatalogWatcher::onDebounceTimeout);

	refreshWatches();
}

void CatalogWatcher::setCatalog(Catalog catalog)
{
	m_catalog = std::move(catalog);
}

void CatalogWatcher::setConfig(const PluginConfig &config)
{
	m_config = config;
	refreshWatches();
}

void CatalogWatcher::refreshWatches()
{
	if (!m_watcher.directories().isEmpty()) {
		m_watcher.removePaths(m_watcher.directories());
	}
	if (!m_watcher.files().isEmpty()) {
		m_watcher.removePaths(m_watcher.files());
	}

	if (!m_config.autoSync || m_config.enabledIds.isEmpty()) {
		return;
	}

	const QFileInfo info(m_servicesPath);
	const QString dirPath = info.absolutePath();
	if (QDir(dirPath).exists()) {
		m_watcher.addPath(dirPath);
	} else {
		QDir parent(dirPath);
		if (parent.cdUp() && parent.exists()) {
			m_watcher.addPath(parent.absolutePath());
		}
	}

	if (QFile::exists(m_servicesPath)) {
		m_watcher.addPath(m_servicesPath);
	}
}

SyncReport CatalogWatcher::syncNow()
{
	m_writingSelf = true;
	SyncReport report = syncServicesFile(m_servicesPath,
					     m_bundledSeedPath,
					     m_catalog,
					     m_config.enabledIds,
					     m_config.managedNames,
					     m_config.pinSelectedTop);
	m_writingSelf = false;

	if (report.status != SyncStatus::Error) {
		m_config.managedNames = report.activeManagedNames;
	}

	refreshWatches();
	emit syncFinished(report);
	return report;
}

ServicesSnapshot CatalogWatcher::inspect() const
{
	return inspectServicesFile(m_servicesPath, m_bundledSeedPath, m_config.managedNames);
}

void CatalogWatcher::onFilesystemEvent()
{
	if (!m_config.autoSync || m_config.enabledIds.isEmpty() || m_writingSelf) {
		return;
	}
	refreshWatches();
	m_debounceTimer.start();
}

void CatalogWatcher::onDebounceTimeout()
{
	if (!m_config.autoSync || m_config.enabledIds.isEmpty() || m_writingSelf) {
		return;
	}
	syncNow();
}

} // namespace streamroster
