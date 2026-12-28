#pragma once

#include "catalog.hpp"

#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QObject>
#include <QPointer>
#include <QString>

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

	bool isBusy() const { return !m_reply.isNull(); }
	const QString &catalogUrl() const { return m_catalogUrl; }

	void checkForUpdates(const Catalog &currentCatalog, bool interactive);
	void cancel();

signals:
	void updateFinished(const CatalogUpdateResult &result);

private slots:
	void onReadyRead();
	void onDownloadProgress(qint64 bytesReceived, qint64 bytesTotal);
	void onReplyFinished();

private:
	QString m_catalogUrl;
	QString m_cacheFilePath;
	QNetworkAccessManager m_nam;
	QPointer<QNetworkReply> m_reply;
	QByteArray m_buffer;
	Catalog m_currentCatalog;
	bool m_interactive = false;
	bool m_oversized = false;
};

} // namespace streamroster
