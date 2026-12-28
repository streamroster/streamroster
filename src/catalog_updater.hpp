#pragma once

#include "catalog.hpp"
#include "http_fetch.hpp"

#include <QObject>
#include <QString>

#include <memory>

namespace streamroster {

enum class UpdateStatus {
	Updated,
	AlreadyUpToDate,
	Error,
};

struct CatalogUpdateResult {
	UpdateStatus status = UpdateStatus::AlreadyUpToDate;
	bool interactive = false;
	Catalog catalog;
	QString message;
};

// Fetches and validates catalog.json over HTTPS and caches it locally.
class CatalogUpdater : public QObject {
	Q_OBJECT

public:
	CatalogUpdater(QString catalogUrl, QString cacheFilePath, QObject *parent = nullptr);
	~CatalogUpdater() override;

	bool isBusy() const { return m_activeRequest != nullptr; }
	const QString &catalogUrl() const { return m_catalogUrl; }

	void checkForUpdates(const Catalog &currentCatalog, bool interactive);
	void cancel();

signals:
	void updateFinished(const CatalogUpdateResult &result);

private:
	void handleResponse(HttpResponse response);

	QString m_catalogUrl;
	QString m_cacheFilePath;
	std::shared_ptr<HttpRequestHandle> m_activeRequest;
	Catalog m_currentCatalog;
	bool m_interactive = false;
};

} // namespace streamroster
