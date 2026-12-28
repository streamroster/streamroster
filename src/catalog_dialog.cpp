#include "catalog_dialog.hpp"

#include <QFormLayout>
#include <QFrame>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QMessageBox>
#include <QSizePolicy>
#include <QTabWidget>

namespace streamroster {

namespace {

constexpr int kBitratePresets[] = {96, 128, 160, 192, 256, 320};

} // namespace

CatalogDialog::CatalogDialog(const PluginConfig &initialConfig,
			     CatalogWatcher *watcher,
			     SecondAudioController *secondAudio,
			     ApplyCallback onApply,
			     CheckUpdatesCallback onCheckUpdates,
			     QWidget *parent)
	: QDialog(parent),
	  m_watcher(watcher),
	  m_secondAudio(secondAudio),
	  m_onApply(std::move(onApply)),
	  m_onCheckUpdates(std::move(onCheckUpdates)),
	  m_config(initialConfig)
{
	setWindowTitle(QString("StreamRoster (v%1)").arg(STREAMROSTER_VERSION));
	setMinimumSize(640, 620);
	resize(680, 660);

	auto *root = new QVBoxLayout(this);
	root->setContentsMargins(14, 14, 14, 14);
	root->setSpacing(12);

	auto *tabs = new QTabWidget(this);

	// Tab 1: Service Catalog
	auto *catalogTab = new QWidget(tabs);
	auto *catLayout = new QVBoxLayout(catalogTab);
	catLayout->setContentsMargins(12, 12, 12, 12);
	catLayout->setSpacing(10);

	auto *intro = new QLabel(
		"Select the verified streaming services you want available in Settings -> Stream. "
		"Every listed entry is submitted and maintained directly by its service operator. "
		"Nothing is added until you opt in and click Apply, and official built-in services are never overwritten.",
		catalogTab);
	intro->setWordWrap(true);
	intro->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Minimum);
	catLayout->addWidget(intro);

	m_filterEdit = new QLineEdit(catalogTab);
	m_filterEdit->setPlaceholderText("Filter services by name, category, or operator...");
	m_filterEdit->setClearButtonEnabled(true);
	catLayout->addWidget(m_filterEdit);

	m_scrollArea = new QScrollArea(catalogTab);
	m_scrollArea->setWidgetResizable(true);
	m_scrollArea->setFrameShape(QFrame::StyledPanel);
	m_scrollArea->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
	m_scrollArea->setMinimumHeight(180);

	m_listContainer = new QWidget(m_scrollArea);
	m_listLayout = new QVBoxLayout(m_listContainer);
	m_listLayout->setContentsMargins(8, 8, 8, 8);
	m_listLayout->setSpacing(8);
	m_listLayout->addStretch(1);
	m_scrollArea->setWidget(m_listContainer);
	catLayout->addWidget(m_scrollArea, 1);

	auto *optionsGroup = new QGroupBox("Sync Options", catalogTab);
	optionsGroup->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
	auto *optionsLayout = new QVBoxLayout(optionsGroup);
	optionsLayout->setContentsMargins(10, 6, 10, 8);
	optionsLayout->setSpacing(6);

	m_autoSyncCheck = new QCheckBox("Keep selected services synced after automatic service-list updates", optionsGroup);
	m_autoSyncCheck->setChecked(initialConfig.autoSync);
	m_autoSyncCheck->setMinimumHeight(26);
	m_autoSyncCheck->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
	optionsLayout->addWidget(m_autoSyncCheck);

	m_pinTopCheck = new QCheckBox("Pin selected services near the top of the Service dropdown", optionsGroup);
	m_pinTopCheck->setChecked(initialConfig.pinSelectedTop);
	m_pinTopCheck->setMinimumHeight(26);
	m_pinTopCheck->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
	optionsLayout->addWidget(m_pinTopCheck);

	m_checkStartupUpdatesCheck = new QCheckBox("Check GitHub for official catalog updates on startup", optionsGroup);
	m_checkStartupUpdatesCheck->setChecked(initialConfig.checkCatalogUpdatesOnStartup);
	m_checkStartupUpdatesCheck->setMinimumHeight(26);
	m_checkStartupUpdatesCheck->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
	optionsLayout->addWidget(m_checkStartupUpdatesCheck);

	catLayout->addWidget(optionsGroup);

	m_statusLabel = new QLabel(catalogTab);
	m_statusLabel->setWordWrap(true);
	m_statusLabel->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Minimum);
	QFont boldFont = m_statusLabel->font();
	boldFont.setBold(true);
	m_statusLabel->setFont(boldFont);
	catLayout->addWidget(m_statusLabel);

	m_pathLabel = new QLabel(catalogTab);
	m_pathLabel->setWordWrap(true);
	m_pathLabel->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Minimum);
	m_pathLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
	catLayout->addWidget(m_pathLabel);

	auto *catActionsRow = new QHBoxLayout();
	auto *reopenHint = new QLabel("Reopen Settings -> Stream after clicking Apply.", catalogTab);
	reopenHint->setWordWrap(true);
	m_checkUpdatesButton = new QPushButton("Check for Updates", catalogTab);
	m_removeAllButton = new QPushButton("Remove All Services", catalogTab);
	catActionsRow->addWidget(reopenHint, 1);
	catActionsRow->addWidget(m_checkUpdatesButton);
	catActionsRow->addWidget(m_removeAllButton);
	catLayout->addLayout(catActionsRow);

	tabs->addTab(catalogTab, "Service Catalog");

	// Tab 2: Second Audio Track
	auto *audioTab = new QWidget(tabs);
	auto *audioLayout = new QVBoxLayout(audioTab);
	audioLayout->setContentsMargins(12, 12, 12, 12);
	audioLayout->setSpacing(12);

	auto *audioIntro = new QLabel(
		"Attach a second AAC audio track to your live stream (for clean VODs or alternate-audio "
		"destinations) even when your selected service hides the built-in VOD Track option.",
		audioTab);
	audioIntro->setWordWrap(true);
	audioIntro->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Minimum);
	audioLayout->addWidget(audioIntro);

	auto *audioGroup = new QGroupBox("Second Audio Track Settings", audioTab);
	audioGroup->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
	auto *audioGroupLayout = new QVBoxLayout(audioGroup);
	audioGroupLayout->setContentsMargins(10, 6, 10, 8);
	audioGroupLayout->setSpacing(8);

	m_secondAudioEnabledCheck = new QCheckBox("Enable second AAC audio track on stream start", audioGroup);
	m_secondAudioEnabledCheck->setChecked(initialConfig.secondAudioEnabled);
	m_secondAudioEnabledCheck->setMinimumHeight(26);
	m_secondAudioEnabledCheck->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
	audioGroupLayout->addWidget(m_secondAudioEnabledCheck);

	m_secondAudioManagedOnlyCheck = new QCheckBox(
		"Only attach when streaming to a StreamRoster-managed service (recommended)", audioGroup);
	m_secondAudioManagedOnlyCheck->setChecked(initialConfig.secondAudioManagedOnly);
	m_secondAudioManagedOnlyCheck->setMinimumHeight(26);
	m_secondAudioManagedOnlyCheck->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
	audioGroupLayout->addWidget(m_secondAudioManagedOnlyCheck);

	auto *audioForm = new QFormLayout();
	audioForm->setSpacing(8);
	m_trackCombo = new QComboBox(audioGroup);
	for (int t = 1; t <= 6; ++t) {
		const QString label = (t == 2) ? QString("Track %1 (Recommended)").arg(t) : QString("Track %1").arg(t);
		m_trackCombo->addItem(label, t);
	}
	const int trackIdx = m_trackCombo->findData(initialConfig.secondAudioTrack);
	m_trackCombo->setCurrentIndex(trackIdx >= 0 ? trackIdx : 1);
	audioForm->addRow("Clean-mix audio track:", m_trackCombo);

	m_bitrateCombo = new QComboBox(audioGroup);
	int bitrateIdx = -1;
	for (int br : kBitratePresets) {
		m_bitrateCombo->addItem(QString("%1 kbps").arg(br), br);
		if (br == initialConfig.secondAudioBitrate) {
			bitrateIdx = m_bitrateCombo->count() - 1;
		}
	}
	if (bitrateIdx < 0) {
		m_bitrateCombo->addItem(QString("%1 kbps").arg(initialConfig.secondAudioBitrate),
					initialConfig.secondAudioBitrate);
		bitrateIdx = m_bitrateCombo->count() - 1;
	}
	m_bitrateCombo->setCurrentIndex(bitrateIdx);
	audioForm->addRow("Audio bitrate:", m_bitrateCombo);
	audioGroupLayout->addLayout(audioForm);

	m_secondAudioStatusLabel = new QLabel(audioGroup);
	m_secondAudioStatusLabel->setWordWrap(true);
	m_secondAudioStatusLabel->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Minimum);
	audioGroupLayout->addWidget(m_secondAudioStatusLabel);

	audioLayout->addWidget(audioGroup);

	auto *audioHint = new QLabel(
		"How to set up your mix: open Edit -> Advanced Audio Properties and uncheck Track 2 on any "
		"source you want excluded (such as music). If a built-in VOD track is already active, StreamRoster "
		"leaves it untouched. Changes take effect on your next stream.",
		audioTab);
	audioHint->setWordWrap(true);
	audioHint->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Minimum);
	audioLayout->addWidget(audioHint);
	audioLayout->addStretch(1);

	tabs->addTab(audioTab, "Second Audio Track");
	root->addWidget(tabs, 1);

	// Shared footer
	auto *footer = new QHBoxLayout();
	m_creditLabel = new QLabel(QString("StreamRoster v%1 (GPL-2.0)").arg(STREAMROSTER_VERSION), this);
	m_applyButton = new QPushButton("Apply", this);
	m_applyButton->setDefault(true);
	auto *closeBtn = new QPushButton("Close", this);

	footer->addWidget(m_creditLabel);
	footer->addStretch();
	footer->addWidget(m_applyButton);
	footer->addWidget(closeBtn);
	root->addLayout(footer);

	connect(m_filterEdit, &QLineEdit::textChanged, this, &CatalogDialog::onFilterTextChanged);
	connect(m_secondAudioEnabledCheck, &QCheckBox::toggled, this, &CatalogDialog::onSecondAudioToggled);
	connect(m_applyButton, &QPushButton::clicked, this, &CatalogDialog::onApplyClicked);
	connect(m_checkUpdatesButton, &QPushButton::clicked, this, &CatalogDialog::onCheckUpdatesClicked);
	connect(m_removeAllButton, &QPushButton::clicked, this, &CatalogDialog::onRemoveAllClicked);
	connect(closeBtn, &QPushButton::clicked, this, &QDialog::reject);

	onSecondAudioToggled(m_secondAudioEnabledCheck->isChecked());
	refreshState(initialConfig);
}

void CatalogDialog::populateList(const QSet<QString> &enabledIds)
{
	for (const ServiceRow &row : m_rows) {
		if (row.container) {
			m_listLayout->removeWidget(row.container);
			row.container->deleteLater();
		}
	}
	m_rows.clear();

	if (!m_watcher) {
		return;
	}

	const ServicesSnapshot snap = m_watcher->inspect();
	for (const CatalogEntry &entry : m_watcher->catalog().entries) {
		const bool upstreamConflict = snap.upstreamLowerNames.contains(entry.name.toLower());

		auto *card = new QFrame(m_listContainer);
		card->setFrameShape(QFrame::StyledPanel);
		card->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Minimum);

		auto *cardLayout = new QVBoxLayout(card);
		cardLayout->setContentsMargins(10, 8, 10, 8);
		cardLayout->setSpacing(4);

		auto *check = new QCheckBox(entry.name, card);
		QFont titleFont = check->font();
		titleFont.setBold(true);
		check->setFont(titleFont);
		check->setMinimumHeight(24);
		if (upstreamConflict) {
			check->setEnabled(false);
			check->setChecked(false);
			check->setToolTip("This service is already provided natively in your services.json and will not be overwritten.");
		} else {
			check->setChecked(enabledIds.contains(entry.id));
		}
		connect(check, &QCheckBox::toggled, this, &CatalogDialog::onSelectionChanged);
		cardLayout->addWidget(check);

		QStringList metaParts;
		metaParts.append(entry.category);
		metaParts.append(entry.serverCount == 1 ? "1 server" : QString("%1 servers").arg(entry.serverCount));
		if (entry.supportsMultitrack) {
			metaParts.append("Enhanced Broadcasting");
		}
		if (!entry.maintainer.isEmpty()) {
			metaParts.append(QString("Maintained by %1").arg(entry.maintainer));
		}
		if (upstreamConflict) {
			metaParts.append("Already built-in");
		}

		auto *metaLabel = new QLabel(metaParts.join("  |  "), card);
		metaLabel->setWordWrap(true);
		metaLabel->setEnabled(false);
		metaLabel->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Minimum);
		cardLayout->addWidget(metaLabel);

		if (!entry.description.isEmpty()) {
			auto *descLabel = new QLabel(entry.description, card);
			descLabel->setWordWrap(true);
			descLabel->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Minimum);
			cardLayout->addWidget(descLabel);
		}

		// Insert above the trailing stretch item.
		m_listLayout->insertWidget(m_listLayout->count() - 1, card);

		ServiceRow row;
		row.id = entry.id;
		row.searchText = (entry.name + " " + entry.category + " " + entry.maintainer + " " + entry.description).toLower();
		row.container = card;
		row.checkBox = check;
		m_rows.append(row);
	}

	onFilterTextChanged(m_filterEdit->text());
	updateSummary(snap);
}

void CatalogDialog::refreshState(const PluginConfig &currentConfig)
{
	m_config = currentConfig;
	m_autoSyncCheck->setChecked(currentConfig.autoSync);
	m_pinTopCheck->setChecked(currentConfig.pinSelectedTop);
	m_checkStartupUpdatesCheck->setChecked(currentConfig.checkCatalogUpdatesOnStartup);
	m_secondAudioEnabledCheck->setChecked(currentConfig.secondAudioEnabled);
	m_secondAudioManagedOnlyCheck->setChecked(currentConfig.secondAudioManagedOnly);
	const int trackIdx = m_trackCombo->findData(currentConfig.secondAudioTrack);
	if (trackIdx >= 0) {
		m_trackCombo->setCurrentIndex(trackIdx);
	}
	const int brIdx = m_bitrateCombo->findData(currentConfig.secondAudioBitrate);
	if (brIdx >= 0) {
		m_bitrateCombo->setCurrentIndex(brIdx);
	}
	onSecondAudioToggled(currentConfig.secondAudioEnabled);

	populateList(currentConfig.enabledIdSet());

	if (m_watcher) {
		m_pathLabel->setText(QString("Target file: %1").arg(m_watcher->servicesPath()));
		m_creditLabel->setText(QString("StreamRoster v%1 (Catalog rev %2, GPL-2.0)")
					       .arg(STREAMROSTER_VERSION)
					       .arg(m_watcher->catalog().revision));
	}
	if (m_secondAudio) {
		m_secondAudioStatusLabel->setText(QString("Last stream: %1").arg(m_secondAudio->lastStatus()));
	}
}

void CatalogDialog::refreshStatusOnly(const PluginConfig &currentConfig)
{
	m_config.managedNames = currentConfig.managedNames;
	if (m_watcher) {
		updateSummary(m_watcher->inspect());
		m_pathLabel->setText(QString("Target file: %1").arg(m_watcher->servicesPath()));
		m_creditLabel->setText(QString("StreamRoster v%1 (Catalog rev %2, GPL-2.0)")
					       .arg(STREAMROSTER_VERSION)
					       .arg(m_watcher->catalog().revision));
	}
	if (m_secondAudio) {
		m_secondAudioStatusLabel->setText(QString("Last stream: %1").arg(m_secondAudio->lastStatus()));
	}
}

void CatalogDialog::handleCatalogUpdateResult(const CatalogUpdateResult &result, const PluginConfig &currentConfig)
{
	m_checkUpdatesButton->setEnabled(true);
	m_checkUpdatesButton->setText("Check for Updates");

	if (result.status == UpdateStatus::Updated) {
		const QSet<QString> checkedNow = readForm().enabledIdSet();
		m_config.managedNames = currentConfig.managedNames;
		populateList(checkedNow);
		if (m_watcher) {
			m_creditLabel->setText(QString("StreamRoster v%1 (Catalog rev %2, GPL-2.0)")
						       .arg(STREAMROSTER_VERSION)
						       .arg(m_watcher->catalog().revision));
		}
	}

	if (!result.interactive) {
		return;
	}

	if (result.status == UpdateStatus::Error) {
		QMessageBox::warning(this, "StreamRoster Catalog Update", result.message);
	} else {
		QMessageBox::information(this, "StreamRoster Catalog Update", result.message);
	}
}

void CatalogDialog::updateSummary(const ServicesSnapshot &snap)
{
	int checkedCount = 0;
	for (const ServiceRow &row : m_rows) {
		if (row.checkBox && row.checkBox->isChecked()) {
			++checkedCount;
		}
	}

	const int activeCount = m_config.managedNames.size();
	if (!snap.fileExists && activeCount == 0 && checkedCount == 0) {
		m_statusLabel->setText("Status: No StreamRoster services selected.");
	} else if (snap.fileExists && !snap.validJson) {
		m_statusLabel->setText(QString("Error: %1").arg(snap.error));
	} else if (activeCount == 0) {
		m_statusLabel->setText(QString("Status: 0 active (%1 selected to add on Apply).").arg(checkedCount));
	} else {
		m_statusLabel->setText(QString("Status: Active (%1): %2")
					       .arg(activeCount)
					       .arg(m_config.managedNames.join(", ")));
	}

	m_removeAllButton->setEnabled(activeCount > 0 || checkedCount > 0);
}

PluginConfig CatalogDialog::readForm() const
{
	PluginConfig cfg = m_config;
	cfg.autoSync = m_autoSyncCheck->isChecked();
	cfg.pinSelectedTop = m_pinTopCheck->isChecked();
	cfg.checkCatalogUpdatesOnStartup = m_checkStartupUpdatesCheck->isChecked();
	cfg.enabledIds.clear();

	for (const ServiceRow &row : m_rows) {
		if (row.checkBox && row.checkBox->isChecked()) {
			cfg.enabledIds.append(row.id);
		}
	}

	cfg.secondAudioEnabled = m_secondAudioEnabledCheck->isChecked();
	cfg.secondAudioManagedOnly = m_secondAudioManagedOnlyCheck->isChecked();
	cfg.secondAudioTrack = m_trackCombo->currentData().toInt();
	cfg.secondAudioBitrate = m_bitrateCombo->currentData().toInt();
	cfg.clamp();
	return cfg;
}

void CatalogDialog::onFilterTextChanged(const QString &text)
{
	const QString needle = text.trimmed().toLower();
	for (const ServiceRow &row : m_rows) {
		if (!row.container) {
			continue;
		}
		const bool match = needle.isEmpty() || row.searchText.contains(needle);
		row.container->setVisible(match);
	}
}

void CatalogDialog::onSelectionChanged()
{
	if (m_watcher) {
		updateSummary(m_watcher->inspect());
	}
}

void CatalogDialog::onSecondAudioToggled(bool checked)
{
	m_secondAudioManagedOnlyCheck->setEnabled(checked);
	m_trackCombo->setEnabled(checked);
	m_bitrateCombo->setEnabled(checked);
}

void CatalogDialog::onApplyClicked()
{
	const PluginConfig updated = readForm();
	if (!m_onApply) {
		return;
	}

	const SyncReport report = m_onApply(updated);
	PluginConfig refreshed = updated;
	if (report.status != SyncStatus::Error) {
		refreshed.managedNames = report.activeManagedNames;
	}
	refreshState(refreshed);

	if (report.status == SyncStatus::Error) {
		QMessageBox::warning(this, "StreamRoster Sync Error", report.error);
		return;
	}

	QStringList summaryParts;
	if (report.activeManagedNames.isEmpty()) {
		summaryParts.append("Services: none active.");
	} else {
		summaryParts.append(QString("Services synced (%1): %2.")
					    .arg(report.activeManagedNames.size())
					    .arg(report.activeManagedNames.join(", ")));
	}
	if (refreshed.secondAudioEnabled) {
		summaryParts.append(QString("Second audio track: enabled (Track %1 at %2 kbps).")
					    .arg(refreshed.secondAudioTrack)
					    .arg(refreshed.secondAudioBitrate));
	} else {
		summaryParts.append("Second audio track: disabled.");
	}
	if (!report.skippedUpstreamConflicts.isEmpty()) {
		summaryParts.append(QString("Skipped (already built-in): %1.")
					    .arg(report.skippedUpstreamConflicts.join(", ")));
	}
	if (report.status == SyncStatus::Updated) {
		summaryParts.append("\nReopen Settings -> Stream to refresh the Service dropdown.");
	}

	QMessageBox::information(this, "StreamRoster", summaryParts.join("\n"));
}

void CatalogDialog::onCheckUpdatesClicked()
{
	if (!m_onCheckUpdates) {
		return;
	}
	m_checkUpdatesButton->setEnabled(false);
	m_checkUpdatesButton->setText("Checking...");
	m_onCheckUpdates();
}

void CatalogDialog::onRemoveAllClicked()
{
	for (const ServiceRow &row : m_rows) {
		if (row.checkBox && row.checkBox->isEnabled()) {
			row.checkBox->blockSignals(true);
			row.checkBox->setChecked(false);
			row.checkBox->blockSignals(false);
		}
	}
	onApplyClicked();
}

} // namespace streamroster
