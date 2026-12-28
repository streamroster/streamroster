#pragma once

#include "config.hpp"

#include <QFileSystemWatcher>
#include <QJsonObject>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <QVector>

namespace streamroster {

struct CatalogEntry {
	QString id;
	QString name;
	QString category;
	QString maintainer;
	QString description;
	QString website;
	bool supportsMultitrack = false;
	int serverCount = 0;
	QJsonObject service;
};

struct Catalog {
	int version = 0;
	int revision = 1;
	QVector<CatalogEntry> entries;

	const CatalogEntry *findById(const QString &id) const;
	bool hasSameEntries(const Catalog &other) const;
};

enum class SyncStatus {
	Updated,
	AlreadyUpToDate,
	Error,
};

struct SyncReport {
	SyncStatus status = SyncStatus::AlreadyUpToDate;
	QStringList activeManagedNames;
	QStringList skippedUpstreamConflicts;
	QString error;
};

inline constexpr qint64 kMaxCatalogBytes = 2 * 1024 * 1024;

bool loadCatalogBytes(const QByteArray &data, Catalog *catalogOut, QString *errorOut = nullptr);
bool loadCatalogFile(const QString &catalogPath, Catalog *catalogOut, QString *errorOut = nullptr);
bool loadBestCatalog(const QString &bundledPath,
		     const QString &cachePath,
		     Catalog *catalogOut,
		     bool *usedCacheOut = nullptr,
		     QString *errorOut = nullptr);
bool saveCatalogCacheAtomic(const QString &cachePath, const QByteArray &rawJson, QString *errorOut = nullptr);
bool isPublicHttpsUrl(const QString &raw);
QJsonObject sanitizeServiceObject(const QJsonObject &rawService, QString *errorOut = nullptr);

// Apply the user's selected catalog entries to OBS's services.json.
SyncReport syncServicesFile(const QString &servicesPath,
			    const QString &bundledSeedPath,
			    const Catalog &catalog,
			    const QStringList &enabledIds,
			    const QStringList &previousManagedNames,
			    bool pinSelectedTop);

struct ServicesSnapshot {
	bool fileExists = false;
	bool validJson = false;
	QSet<QString> installedLowerNames;
	QSet<QString> upstreamLowerNames;
	QString error;
};

ServicesSnapshot inspectServicesFile(const QString &servicesPath,
				     const QString &bundledSeedPath,
				     const QStringList &managedNames);

// Watches plugin_config/rtmp-services to re-sync selected entries after OBS updates services.json.
class CatalogWatcher : public QObject {
	Q_OBJECT

public:
	CatalogWatcher(QString servicesPath, QString bundledSeedPath, QObject *parent = nullptr);

	void setCatalog(Catalog catalog);
	void setConfig(const PluginConfig &config);

	SyncReport syncNow();
	ServicesSnapshot inspect() const;

	const QString &servicesPath() const { return m_servicesPath; }
	const Catalog &catalog() const { return m_catalog; }

signals:
	void syncFinished(const SyncReport &report);

private slots:
	void onFilesystemEvent();
	void onDebounceTimeout();

private:
	void refreshWatches();

	QString m_servicesPath;
	QString m_bundledSeedPath;
	Catalog m_catalog;
	PluginConfig m_config;
	bool m_writingSelf = false;
	QFileSystemWatcher m_watcher;
	QTimer m_debounceTimer;
};

} // namespace streamroster
