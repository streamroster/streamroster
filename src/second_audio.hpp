#pragma once

#include "config.hpp"

#include <QObject>
#include <QString>
#include <QTimer>
#include <obs.h>

namespace streamroster {

class SecondAudioController : public QObject {
	Q_OBJECT

public:
	explicit SecondAudioController(QObject *parent = nullptr);
	~SecondAudioController() override;

	SecondAudioController(const SecondAudioController &) = delete;
	SecondAudioController &operator=(const SecondAudioController &) = delete;

	void onStreamingStarting(const PluginConfig &config);
	void onStreamingStopped();
	void shutdown();

	const QString &lastStatus() const { return m_lastStatus; }

private slots:
	void onCleanupTimerTick();

private:
	bool tryDetachAndRelease();
	static bool isManagedService(obs_service_t *service, const PluginConfig &config);

	obs_weak_encoder_t *m_weakEncoder = nullptr;
	bool m_ownsStrongRef = false;
	QTimer m_cleanupTimer;
	int m_cleanupAttempts = 0;
	QString m_lastStatus = "Idle (no stream started yet)";
};

} // namespace streamroster
