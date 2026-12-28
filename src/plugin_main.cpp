#include "catalog.hpp"
#include "catalog_dialog.hpp"
#include "catalog_updater.hpp"
#include "config.hpp"
#include "second_audio.hpp"

#include <QDir>
#include <QMetaObject>
#include <QPointer>
#include <QTimer>
#include <QWidget>

#include <obs-frontend-api.h>
#include <obs-module.h>

#include <memory>

OBS_DECLARE_MODULE()
OBS_MODULE_USE_DEFAULT_LOCALE("streamroster", "en-US")
OBS_MODULE_AUTHOR("StreamRoster Contributors")

MODULE_EXPORT const char *obs_module_name(void)
{
	return "StreamRoster";
}

MODULE_EXPORT const char *obs_module_id(void)
{
	return "org.streamroster.plugin";
}

MODULE_EXPORT const char *obs_module_version(void)
{
	return STREAMROSTER_VERSION;
}

MODULE_EXPORT const char *obs_module_description(void)
{
	return "Opt-in registry of officially maintained streaming service definitions "
	       "with optional native second audio track support.";
}

namespace {

using namespace streamroster;

struct PluginState {
	QString configFilePath;
	QString catalogCachePath;
	PluginConfig config;
	std::unique_ptr<CatalogWatcher> watcher;
	std::unique_ptr<CatalogUpdater> updater;
	std::unique_ptr<SecondAudioController> secondAudio;
	QPointer<CatalogDialog> dialog;
	bool initialized = false;
	bool applying = false;
	bool exiting = false;
};

PluginState *g_state = nullptr;

QString resolveConfigFile()
{
	char *raw = obs_module_config_path("settings.json");
	if (!raw) {
		return {};
	}
	QString path = QString::fromUtf8(raw);
	bfree(raw);
	return path;
}

QString resolveCatalogCacheFile()
{
	char *raw = obs_module_config_path("catalog-cache.json");
	if (!raw) {
		return {};
	}
	QString path = QString::fromUtf8(raw);
	bfree(raw);
	return path;
}

QString resolveBundledCatalogPath()
{
	char *raw = obs_module_file("catalog.json");
	if (!raw) {
		return {};
	}
	QString path = QString::fromUtf8(raw);
	bfree(raw);
	return path;
}

QString resolveRtmpServicesJsonPath()
{
	char *raw = obs_module_config_path("");
	if (!raw) {
		return {};
	}
	QDir modDir(QString::fromUtf8(raw));
	bfree(raw);
	return QDir::cleanPath(modDir.filePath("../rtmp-services/services.json"));
}

QString resolveUpstreamBundledServicesPath()
{
	obs_module_t *rtmpMod = obs_get_module("rtmp-services");
	if (!rtmpMod) {
		return {};
	}
	char *raw = obs_find_module_file(rtmpMod, "services.json");
	if (!raw) {
		return {};
	}
	QString path = QString::fromUtf8(raw);
	bfree(raw);
	return path;
}

void persistConfig()
{
	if (!g_state || g_state->configFilePath.isEmpty()) {
		return;
	}
	QString err;
	if (!saveConfig(g_state->configFilePath, g_state->config, &err)) {
		blog(LOG_WARNING, "[streamroster] failed saving config: %s", err.toUtf8().constData());
	}
}

void logSyncReport(const SyncReport &report)
{
	if (report.status == SyncStatus::Updated) {
		blog(LOG_INFO, "[streamroster] synced %d service(s): %s",
		     static_cast<int>(report.activeManagedNames.size()),
		     report.activeManagedNames.join(", ").toUtf8().constData());
	} else if (report.status == SyncStatus::Error) {
		blog(LOG_WARNING, "[streamroster] sync failed: %s", report.error.toUtf8().constData());
	}
	if (!report.skippedUpstreamConflicts.isEmpty()) {
		blog(LOG_INFO, "[streamroster] skipped built-in service conflict(s): %s",
		     report.skippedUpstreamConflicts.join(", ").toUtf8().constData());
	}
}

SyncReport applyConfigAndSync(const PluginConfig &updated)
{
	if (!g_state || !g_state->watcher) {
		SyncReport err;
		err.status = SyncStatus::Error;
		err.error = "StreamRoster is still initializing.";
		return err;
	}

	g_state->applying = true;
	g_state->config = updated;
	g_state->config.clamp();
	g_state->watcher->setConfig(g_state->config);

	const SyncReport report = g_state->watcher->syncNow();
	if (report.status != SyncStatus::Error) {
		g_state->config.managedNames = report.activeManagedNames;
		g_state->watcher->setConfig(g_state->config);
	}
	persistConfig();
	g_state->applying = false;
	return report;
}

void openCatalogDialog(void *)
{
	if (!g_state) {
		return;
	}

	if (g_state->dialog) {
		g_state->dialog->refreshState(g_state->config);
		g_state->dialog->raise();
		g_state->dialog->activateWindow();
		return;
	}

	auto *mainWindow = static_cast<QWidget *>(obs_frontend_get_main_window());
	auto *dlg = new CatalogDialog(
		g_state->config,
		g_state->watcher.get(),
		g_state->secondAudio.get(),
		[](const PluginConfig &updated) { return applyConfigAndSync(updated); },
		[]() {
			if (g_state && g_state->updater && g_state->watcher) {
				g_state->updater->checkForUpdates(g_state->watcher->catalog(), true);
			}
		},
		mainWindow);
	dlg->setAttribute(Qt::WA_DeleteOnClose);
	g_state->dialog = dlg;
	dlg->show();
}

void onFrontendEvent(enum obs_frontend_event event, void *)
{
	if (!g_state) {
		return;
	}

	switch (event) {
	case OBS_FRONTEND_EVENT_FINISHED_LOADING: {
		if (g_state->initialized) {
			break;
		}
		g_state->initialized = true;

		const QString catalogPath = resolveBundledCatalogPath();
		Catalog catalog;
		bool usedCache = false;
		QString catErr;
		if (!loadBestCatalog(catalogPath, g_state->catalogCachePath, &catalog, &usedCache, &catErr)) {
			blog(LOG_WARNING, "[streamroster] could not load catalog '%s': %s",
			     catalogPath.toUtf8().constData(), catErr.toUtf8().constData());
		} else {
			blog(LOG_INFO, "[streamroster] loaded catalog v%d rev %d (%d service(s), source=%s)",
			     catalog.version, catalog.revision, static_cast<int>(catalog.entries.size()),
			     usedCache ? "cache" : "bundled");
		}

		g_state->secondAudio = std::make_unique<SecondAudioController>();
		g_state->watcher = std::make_unique<CatalogWatcher>(
			resolveRtmpServicesJsonPath(),
			resolveUpstreamBundledServicesPath());
		g_state->watcher->setCatalog(std::move(catalog));
		g_state->watcher->setConfig(g_state->config);

		g_state->updater = std::make_unique<CatalogUpdater>(
			QString::fromUtf8(STREAMROSTER_CATALOG_URL),
			g_state->catalogCachePath);

		QObject::connect(g_state->updater.get(), &CatalogUpdater::updateFinished,
				 [](const CatalogUpdateResult &result) {
					 if (!g_state || g_state->exiting) {
						 return;
					 }
					 blog(result.status == UpdateStatus::Error ? LOG_WARNING : LOG_INFO,
					      "[streamroster] catalog update: %s",
					      result.message.toUtf8().constData());

					 if (result.status == UpdateStatus::Updated && g_state->watcher) {
						 g_state->watcher->setCatalog(result.catalog);
						 if (g_state->config.autoSync &&
						     !g_state->config.enabledIds.isEmpty()) {
							 const SyncReport syncRep = g_state->watcher->syncNow();
							 if (syncRep.status != SyncStatus::Error) {
								 g_state->config.managedNames =
									 syncRep.activeManagedNames;
								 persistConfig();
							 }
						 }
					 }

					 if (g_state->dialog) {
						 const PluginConfig snapshot = g_state->config;
						 QPointer<CatalogDialog> dlg = g_state->dialog;
						 QMetaObject::invokeMethod(
							 dlg,
							 [dlg, result, snapshot]() {
								 if (dlg) {
									 dlg->handleCatalogUpdateResult(result, snapshot);
								 }
							 },
							 Qt::QueuedConnection);
					 }
				 });

		QObject::connect(g_state->watcher.get(), &CatalogWatcher::syncFinished,
				 [](const SyncReport &report) {
					 logSyncReport(report);
					 if (!g_state || g_state->applying || g_state->exiting) {
						 return;
					 }
					 if (report.status != SyncStatus::Error &&
					     g_state->config.managedNames != report.activeManagedNames) {
						 g_state->config.managedNames = report.activeManagedNames;
						 persistConfig();
					 }
					 if (g_state->dialog) {
						 const PluginConfig snapshot = g_state->config;
						 QPointer<CatalogDialog> dlg = g_state->dialog;
						 QMetaObject::invokeMethod(
							 dlg,
							 [dlg, snapshot]() {
								 if (dlg) {
									 dlg->refreshStatusOnly(snapshot);
								 }
							 },
							 Qt::QueuedConnection);
					 }
				 });

		if (g_state->config.autoSync && !g_state->config.enabledIds.isEmpty()) {
			g_state->watcher->syncNow();

			// Re-check once OBS's startup rtmp-services CDN updater settles.
			QTimer::singleShot(3000, g_state->watcher.get(), []() {
				if (g_state && g_state->watcher && g_state->config.autoSync &&
				    !g_state->config.enabledIds.isEmpty()) {
					g_state->watcher->syncNow();
				}
			});
		}

		if (g_state->config.checkCatalogUpdatesOnStartup && g_state->updater && g_state->watcher) {
			QTimer::singleShot(2000, g_state->updater.get(), []() {
				if (g_state && !g_state->exiting && g_state->updater && g_state->watcher) {
					g_state->updater->checkForUpdates(g_state->watcher->catalog(), false);
				}
			});
		}
		break;
	}

	case OBS_FRONTEND_EVENT_STREAMING_STARTING:
		if (g_state->secondAudio) {
			g_state->secondAudio->onStreamingStarting(g_state->config);
		}
		if (g_state->dialog) {
			const PluginConfig snapshot = g_state->config;
			QPointer<CatalogDialog> dlg = g_state->dialog;
			QMetaObject::invokeMethod(
				dlg,
				[dlg, snapshot]() {
					if (dlg) {
						dlg->refreshStatusOnly(snapshot);
					}
				},
				Qt::QueuedConnection);
		}
		break;

	case OBS_FRONTEND_EVENT_STREAMING_STOPPED:
		if (g_state->secondAudio) {
			g_state->secondAudio->onStreamingStopped();
		}
		if (g_state->dialog) {
			const PluginConfig snapshot = g_state->config;
			QPointer<CatalogDialog> dlg = g_state->dialog;
			QMetaObject::invokeMethod(
				dlg,
				[dlg, snapshot]() {
					if (dlg) {
						dlg->refreshStatusOnly(snapshot);
					}
				},
				Qt::QueuedConnection);
		}
		break;

	case OBS_FRONTEND_EVENT_EXIT:
		g_state->exiting = true;
		if (g_state->updater) {
			g_state->updater->cancel();
			g_state->updater.reset();
		}
		if (g_state->dialog) {
			g_state->dialog->close();
			g_state->dialog.clear();
		}
		if (g_state->watcher && g_state->config.autoSync && !g_state->config.enabledIds.isEmpty()) {
			g_state->watcher->syncNow();
		}
		g_state->watcher.reset();
		if (g_state->secondAudio) {
			g_state->secondAudio->shutdown();
			g_state->secondAudio.reset();
		}
		break;

	default:
		break;
	}
}

} // namespace

bool obs_module_load(void)
{
	g_state = new PluginState();
	g_state->configFilePath = resolveConfigFile();
	g_state->catalogCachePath = resolveCatalogCacheFile();
	g_state->config = loadConfig(g_state->configFilePath);

	obs_frontend_add_event_callback(onFrontendEvent, nullptr);
	obs_frontend_add_tools_menu_item("StreamRoster...", openCatalogDialog, nullptr);

	blog(LOG_INFO, "[streamroster] loaded v%s (enabled=%d, auto_sync=%s, track2=%s)",
	     STREAMROSTER_VERSION,
	     static_cast<int>(g_state->config.enabledIds.size()),
	     g_state->config.autoSync ? "on" : "off",
	     g_state->config.secondAudioEnabled ? "on" : "off");
	return true;
}

void obs_module_unload(void)
{
	if (!g_state) {
		return;
	}

	obs_frontend_remove_event_callback(onFrontendEvent, nullptr);
	if (g_state->updater) {
		g_state->updater->cancel();
		g_state->updater.reset();
	}
	if (g_state->secondAudio) {
		g_state->secondAudio->shutdown();
		g_state->secondAudio.reset();
	}
	g_state->watcher.reset();
	delete g_state;
	g_state = nullptr;
}
