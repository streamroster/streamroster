#include "catalog_updater.hpp"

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
	if (m_activeRequest) {
		m_activeRequest->cancel();
		m_activeRequest.reset();
	}
}

void CatalogUpdater::checkForUpdates(const Catalog &currentCatalog, bool interactive)
{
	if (m_activeRequest) {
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

	HttpRequestOptions opts;
	opts.url = m_catalogUrl;
	opts.userAgent = QString("StreamRoster/%1").arg(STREAMROSTER_VERSION);
	opts.timeoutMs = kRequestTimeoutMs;
	opts.maxBytes = kMaxCatalogBytes;

	m_activeRequest = startHttpsGet(this, opts, [this](HttpResponse resp) {
		handleResponse(std::move(resp));
	});
}

void CatalogUpdater::handleResponse(HttpResponse response)
{
	m_activeRequest.reset();

	CatalogUpdateResult result;
	result.interactive = m_interactive;

	if (response.oversized) {
		result.status = UpdateStatus::Error;
		result.message = "Remote catalog exceeded the 2 MiB safety limit and was rejected.";
		emit updateFinished(result);
		return;
	}

	if (!response.error.isEmpty() || response.httpStatus != 200) {
		result.status = UpdateStatus::Error;
		if (response.httpStatus == 404) {
			result.message = "Remote catalog not found yet (HTTP 404).";
		} else if (response.httpStatus > 0) {
			result.message = QString("Catalog update failed (HTTP %1).").arg(response.httpStatus);
		} else {
			result.message = QString("Could not reach GitHub catalog: %1").arg(response.error);
		}
		emit updateFinished(result);
		return;
	}

	Catalog remote;
	QString parseErr;
	if (!loadCatalogBytes(response.body, &remote, &parseErr)) {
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
	if (!saveCatalogCacheAtomic(m_cacheFilePath, response.body, &saveErr)) {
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
