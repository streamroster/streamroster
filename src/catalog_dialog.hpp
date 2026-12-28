#pragma once

#include "catalog.hpp"
#include "catalog_updater.hpp"
#include "config.hpp"
#include "second_audio.hpp"

#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QScrollArea>
#include <QVBoxLayout>
#include <QVector>

#include <functional>

namespace streamroster {

class CatalogDialog : public QDialog {
	Q_OBJECT

public:
	using ApplyCallback = std::function<SyncReport(const PluginConfig &)>;
	using CheckUpdatesCallback = std::function<void()>;

	CatalogDialog(const PluginConfig &initialConfig,
		      CatalogWatcher *watcher,
		      SecondAudioController *secondAudio,
		      ApplyCallback onApply,
		      CheckUpdatesCallback onCheckUpdates,
		      QWidget *parent = nullptr);

	void refreshState(const PluginConfig &currentConfig);
	void refreshStatusOnly(const PluginConfig &currentConfig);
	void handleCatalogUpdateResult(const CatalogUpdateResult &result, const PluginConfig &currentConfig);

private slots:
	void onFilterTextChanged(const QString &text);
	void onApplyClicked();
	void onRemoveAllClicked();
	void onCheckUpdatesClicked();
	void onSelectionChanged();
	void onSecondAudioToggled(bool checked);

private:
	struct ServiceRow {
		QString id;
		QString searchText;
		QWidget *container = nullptr;
		QCheckBox *checkBox = nullptr;
	};

	void populateList(const QSet<QString> &enabledIds);
	PluginConfig readForm() const;
	void updateSummary(const ServicesSnapshot &snap);

	CatalogWatcher *m_watcher = nullptr;
	SecondAudioController *m_secondAudio = nullptr;
	ApplyCallback m_onApply;
	CheckUpdatesCallback m_onCheckUpdates;
	PluginConfig m_config;

	// Tab 1: Service Catalog
	QLineEdit *m_filterEdit = nullptr;
	QScrollArea *m_scrollArea = nullptr;
	QWidget *m_listContainer = nullptr;
	QVBoxLayout *m_listLayout = nullptr;
	QVector<ServiceRow> m_rows;
	QCheckBox *m_autoSyncCheck = nullptr;
	QCheckBox *m_pinTopCheck = nullptr;
	QCheckBox *m_checkStartupUpdatesCheck = nullptr;
	QLabel *m_statusLabel = nullptr;
	QLabel *m_pathLabel = nullptr;
	QPushButton *m_checkUpdatesButton = nullptr;
	QPushButton *m_removeAllButton = nullptr;
	QLabel *m_creditLabel = nullptr;

	// Tab 2: Second Audio Track
	QCheckBox *m_secondAudioEnabledCheck = nullptr;
	QCheckBox *m_secondAudioManagedOnlyCheck = nullptr;
	QComboBox *m_trackCombo = nullptr;
	QComboBox *m_bitrateCombo = nullptr;
	QLabel *m_secondAudioStatusLabel = nullptr;

	// Shared footer
	QPushButton *m_applyButton = nullptr;
};

} // namespace streamroster
