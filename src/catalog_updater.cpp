#include "catalog_updater.hpp"

#include <QNetworkRequest>
#include <QUrl>

namespace streamroster {

namespace {

constexpr int kRequestTimeoutMs = 10000;

} // namespace

CatalogUpdater::CatalogUpdater(QString catalogUrl, QString cacheFilePath, QObject *parent)
	: QObject(parent),
	  m_catalogUrl(std::move(catalogUrl)),
	  m_cacheFilePath(std::move(cacheFilePath))
{
}

CatalogUpdater::~CatalogUpdater()
{
	cancel();
}

void CatalogUpdater::cancel()
{
	if (m_reply) {
		m_reply->disconnect(this);
		m_reply->abort();
		m_reply->deleteLater();
		m_reply.clear();
	}
	m_buffer.clear();
	m_oversized = false;
}

void CatalogUpdater::checkForUpdates(const Catalog &currentCatalog, bool interactive)
{
	if (m_reply) {
		return;
	}

	if (!isPublicHttpsUrl(m_catalogUrl)) {
		CatalogUpdateResult res;
		res.status = UpdateStatus::Error;
		res.interactive = interactive;
		res.message = "Configured catalog update URL is not a valid public HTTPS URL.";
		emit updateFinished(res);
		return;
	}

	m_currentCatalog = currentCatalog;
	m_interactive = interactive;
	m_buffer.clear();
	m_oversized = false;

	QNetworkRequest req{QUrl(m_catalogUrl)};
	req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
	req.setTransferTimeout(kRequestTimeoutMs);
	req.setHeader(QNetworkRequest::UserAgentHeader, QString("StreamRoster/%1").arg(STREAMROSTER_VERSION));
	req.setRawHeader("Accept", "application/json");

	m_reply = m_nam.get(req);
	connect(m_reply, &QIODevice::readyRead, this, &CatalogUpdater::onReadyRead);
	connect(m_reply, &QNetworkReply::downloadProgress, this, &CatalogUpdater::onDownloadProgress);
	connect(m_reply, &QNetworkReply::finished, this, &CatalogUpdater::onReplyFinished);
}

void CatalogUpdater::onReadyRead()
{
	if (!m_reply || m_oversized) {
		return;
	}
	const QByteArray chunk = m_reply->readAll();
	if (m_buffer.size() + chunk.size() > kMaxCatalogBytes) {
		m_oversized = true;
		m_buffer.clear();
		m_reply->abort();
		return;
	}
	m_buffer.append(chunk);
}

void CatalogUpdater::onDownloadProgress(qint64 bytesReceived, qint64 bytesTotal)
{
	if (!m_reply || m_oversized) {
		return;
	}
	if (bytesReceived > kMaxCatalogBytes || bytesTotal > kMaxCatalogBytes) {
		m_oversized = true;
		m_buffer.clear();
		m_reply->abort();
	}
}

void CatalogUpdater::onReplyFinished()
{
	if (!m_reply) {
		return;
	}

	QNetworkReply *reply = m_reply;
	m_reply.clear();

	if (!m_oversized) {
		const QByteArray tail = reply->readAll();
		if (m_buffer.size() + tail.size() > kMaxCatalogBytes) {
			m_oversized = true;
			m_buffer.clear();
		} else {
			m_buffer.append(tail);
		}
	}

	CatalogUpdateResult result;
	result.interactive = m_interactive;

	const int httpStatus = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
	const QNetworkReply::NetworkError netErr = reply->error();
	const QString netErrStr = reply->errorString();
	const QByteArray payload = std::move(m_buffer);
	m_buffer.clear();
	reply->deleteLater();

	if (m_oversized) {
		result.status = UpdateStatus::Error;
		result.message = "Remote catalog exceeded the 2 MiB safety limit and was rejected.";
		emit updateFinished(result);
		return;
	}

	if (netErr != QNetworkReply::NoError || httpStatus != 200) {
		result.status = UpdateStatus::Error;
		if (httpStatus == 404) {
			result.message = "Remote catalog not found yet (HTTP 404).";
		} else if (httpStatus > 0) {
			result.message = QString("Catalog update failed (HTTP %1).").arg(httpStatus);
		} else {
			result.message = QString("Could not reach GitHub catalog: %1").arg(netErrStr);
		}
		emit updateFinished(result);
		return;
	}

	Catalog remote;
	QString parseErr;
	if (!loadCatalogBytes(payload, &remote, &parseErr)) {
		result.status = UpdateStatus::Error;
		result.message = QString("Remote catalog failed validation: %1").arg(parseErr);
		emit updateFinished(result);
		return;
	}

	// Never downgrade to an older revision than what is already loaded.
	if (remote.revision < m_currentCatalog.revision) {
		result.status = UpdateStatus::AlreadyUpToDate;
		result.catalog = m_currentCatalog;
		result.message = QString("Local catalog (rev %1) is already newer than remote (rev %2).")
					 .arg(m_currentCatalog.revision)
					 .arg(remote.revision);
		emit updateFinished(result);
		return;
	}

	if (remote.revision == m_currentCatalog.revision && remote.hasSameEntries(m_currentCatalog)) {
		result.status = UpdateStatus::AlreadyUpToDate;
		result.catalog = m_currentCatalog;
		result.message = QString("Catalog is already up to date (rev %1, %2 service(s)).")
					 .arg(remote.revision)
					 .arg(remote.entries.size());
		emit updateFinished(result);
		return;
	}

	QString saveErr;
	if (!saveCatalogCacheAtomic(m_cacheFilePath, payload, &saveErr)) {
		result.status = UpdateStatus::Error;
		result.message = QString("Validated remote catalog, but could not cache it locally: %1").arg(saveErr);
		emit updateFinished(result);
		return;
	}

	result.status = UpdateStatus::Updated;
	result.catalog = std::move(remote);
	result.message = QString("Updated catalog to rev %1 (%2 service(s) available).")
				 .arg(result.catalog.revision)
				 .arg(result.catalog.entries.size());
	emit updateFinished(result);
}

} // namespace streamroster
