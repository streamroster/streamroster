#include "config.hpp"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>

#include <algorithm>

namespace streamroster {

namespace {

QStringList readStringList(const QJsonObject &obj, const char *key)
{
	QStringList out;
	if (!obj.contains(key) || !obj.value(key).isArray()) {
		return out;
	}
	const QJsonArray arr = obj.value(key).toArray();
	for (const QJsonValue &v : arr) {
		const QString s = v.toString().trimmed();
		if (!s.isEmpty() && !out.contains(s)) {
			out.append(s);
		}
	}
	return out;
}

QJsonArray toJsonArray(const QStringList &items)
{
	QJsonArray arr;
	for (const QString &s : items) {
		if (!s.trimmed().isEmpty()) {
			arr.append(s.trimmed());
		}
	}
	return arr;
}

} // namespace

void PluginConfig::clamp()
{
	secondAudioTrack = std::clamp(secondAudioTrack, 1, 6);
	secondAudioBitrate = std::clamp(secondAudioBitrate, 64, 320);
}

QSet<QString> PluginConfig::enabledIdSet() const
{
	return QSet<QString>(enabledIds.begin(), enabledIds.end());
}

QSet<QString> PluginConfig::managedNameSet() const
{
	QSet<QString> out;
	for (const QString &name : managedNames) {
		out.insert(name.toLower());
	}
	return out;
}

PluginConfig loadConfig(const QString &configFilePath)
{
	PluginConfig cfg;
	QFile file(configFilePath);
	if (!file.exists() || !file.open(QIODevice::ReadOnly) || file.size() > 1024 * 1024) {
		return cfg;
	}

	QJsonParseError err;
	const QJsonDocument doc = QJsonDocument::fromJson(file.readAll(), &err);
	if (err.error != QJsonParseError::NoError || !doc.isObject()) {
		return cfg;
	}

	const QJsonObject obj = doc.object();
	if (obj.contains("auto_sync") && obj.value("auto_sync").isBool()) {
		cfg.autoSync = obj.value("auto_sync").toBool();
	}
	if (obj.contains("pin_selected_top") && obj.value("pin_selected_top").isBool()) {
		cfg.pinSelectedTop = obj.value("pin_selected_top").toBool();
	}
	if (obj.contains("check_catalog_updates_on_startup") &&
	    obj.value("check_catalog_updates_on_startup").isBool()) {
		cfg.checkCatalogUpdatesOnStartup = obj.value("check_catalog_updates_on_startup").toBool();
	}
	cfg.enabledIds = readStringList(obj, "enabled_ids");
	cfg.managedNames = readStringList(obj, "managed_names");

	if (obj.contains("second_audio_enabled") && obj.value("second_audio_enabled").isBool()) {
		cfg.secondAudioEnabled = obj.value("second_audio_enabled").toBool();
	}
	if (obj.contains("second_audio_managed_only") && obj.value("second_audio_managed_only").isBool()) {
		cfg.secondAudioManagedOnly = obj.value("second_audio_managed_only").toBool();
	}
	if (obj.contains("second_audio_track") && obj.value("second_audio_track").isDouble()) {
		cfg.secondAudioTrack = obj.value("second_audio_track").toInt(cfg.secondAudioTrack);
	}
	if (obj.contains("second_audio_bitrate") && obj.value("second_audio_bitrate").isDouble()) {
		cfg.secondAudioBitrate = obj.value("second_audio_bitrate").toInt(cfg.secondAudioBitrate);
	}

	cfg.clamp();
	return cfg;
}

bool saveConfig(const QString &configFilePath, const PluginConfig &inputConfig, QString *errorOut)
{
	PluginConfig cfg = inputConfig;
	cfg.clamp();

	const QFileInfo info(configFilePath);
	QDir parentDir = info.dir();
	if (!parentDir.exists() && !parentDir.mkpath(".")) {
		if (errorOut) {
			*errorOut = QString("Could not create config directory: %1").arg(parentDir.absolutePath());
		}
		return false;
	}

	QJsonObject obj;
	obj.insert("auto_sync", cfg.autoSync);
	obj.insert("pin_selected_top", cfg.pinSelectedTop);
	obj.insert("check_catalog_updates_on_startup", cfg.checkCatalogUpdatesOnStartup);
	obj.insert("enabled_ids", toJsonArray(cfg.enabledIds));
	obj.insert("managed_names", toJsonArray(cfg.managedNames));
	obj.insert("second_audio_enabled", cfg.secondAudioEnabled);
	obj.insert("second_audio_managed_only", cfg.secondAudioManagedOnly);
	obj.insert("second_audio_track", cfg.secondAudioTrack);
	obj.insert("second_audio_bitrate", cfg.secondAudioBitrate);

	QSaveFile out(configFilePath);
	if (!out.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
		if (errorOut) {
			*errorOut = QString("Could not open config file for writing: %1").arg(out.errorString());
		}
		return false;
	}

	const QByteArray payload = QJsonDocument(obj).toJson(QJsonDocument::Indented);
	if (out.write(payload) != payload.size()) {
		out.cancelWriting();
		if (errorOut) {
			*errorOut = QString("Failed writing config file: %1").arg(out.errorString());
		}
		return false;
	}

	if (!out.commit()) {
		if (errorOut) {
			*errorOut = QString("Failed committing config file: %1").arg(out.errorString());
		}
		return false;
	}

	return true;
}

} // namespace streamroster
