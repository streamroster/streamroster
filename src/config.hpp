#pragma once

#include <QSet>
#include <QString>
#include <QStringList>

namespace streamroster {

struct PluginConfig {
	bool autoSync = true;
	bool pinSelectedTop = true;
	bool checkCatalogUpdatesOnStartup = false;
	QStringList enabledIds;
	QStringList managedNames;

	bool secondAudioEnabled = false;
	bool secondAudioManagedOnly = true;
	int secondAudioTrack = 2;    // 1..6
	int secondAudioBitrate = 160; // kbps (64..320)

	void clamp();
	QSet<QString> enabledIdSet() const;
	QSet<QString> managedNameSet() const;
};

PluginConfig loadConfig(const QString &configFilePath);
bool saveConfig(const QString &configFilePath, const PluginConfig &config, QString *errorOut = nullptr);

} // namespace streamroster
