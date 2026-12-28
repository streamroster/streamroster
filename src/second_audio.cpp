#include "second_audio.hpp"

#include <obs-frontend-api.h>
#include <obs-module.h>
#include <obs.hpp>

#include <cstring>

namespace streamroster {

namespace {

constexpr const char *kEncoderName = "STREAMROSTER_SECOND_AUDIO_V1";
constexpr int kCleanupPollIntervalMs = 50;
constexpr int kMaxCleanupAttempts = 100; // 5 seconds max

} // namespace

SecondAudioController::SecondAudioController(QObject *parent) : QObject(parent)
{
	m_cleanupTimer.setInterval(kCleanupPollIntervalMs);
	connect(&m_cleanupTimer, &QTimer::timeout, this, &SecondAudioController::onCleanupTimerTick);
}

SecondAudioController::~SecondAudioController()
{
	shutdown();
}

bool SecondAudioController::tryDetachAndRelease()
{
	if (!m_weakEncoder) {
		m_ownsStrongRef = false;
		m_cleanupTimer.stop();
		return true;
	}

	// Promote weak ref first so we never dereference a destroyed encoder.
	obs_encoder_t *enc = obs_weak_encoder_get_encoder(m_weakEncoder);
	if (!enc) {
		obs_weak_encoder_release(m_weakEncoder);
		m_weakEncoder = nullptr;
		m_ownsStrongRef = false;
		m_cleanupTimer.stop();
		return true;
	}

	OBSOutputAutoRelease output = obs_frontend_get_streaming_output();
	if ((output && obs_output_active(output)) || obs_encoder_active(enc)) {
		obs_encoder_release(enc);
		return false;
	}

	// Detach from output index 1 if our encoder is still attached there.
	if (output && obs_output_get_audio_encoder(output, 1) == enc) {
		obs_output_set_audio_encoder(output, nullptr, 1);
	}

	// Release our temporary promotion ref first.
	obs_encoder_release(enc);

	// OBS's clear_archive_encoder() releases a borrowed pointer on index 1, stealing
	// 1 refcount on non-Twitch RTMP starts. Re-probe after detaching so we only
	// release our strong ref if the encoder is still alive.
	if (m_ownsStrongRef) {
		obs_encoder_t *probe = obs_weak_encoder_get_encoder(m_weakEncoder);
		if (probe) {
			obs_encoder_release(probe);
			obs_encoder_release(probe);
		}
		m_ownsStrongRef = false;
	}

	obs_weak_encoder_release(m_weakEncoder);
	m_weakEncoder = nullptr;
	m_cleanupTimer.stop();
	blog(LOG_INFO, "[streamroster] detached and released second audio encoder cleanly");
	return true;
}

void SecondAudioController::onCleanupTimerTick()
{
	++m_cleanupAttempts;
	if (tryDetachAndRelease()) {
		return;
	}
	if (m_cleanupAttempts >= kMaxCleanupAttempts) {
		m_cleanupTimer.stop();
		blog(LOG_WARNING,
		     "[streamroster] deferred encoder cleanup timed out while output/encoder remained active; "
		     "will clean up on next stream or exit");
	}
}

bool SecondAudioController::isManagedService(obs_service_t *service, const PluginConfig &config)
{
	if (!service) {
		return false;
	}

	const QSet<QString> managedLower = config.managedNameSet();
	if (managedLower.isEmpty()) {
		return false;
	}

	OBSDataAutoRelease settings = obs_service_get_settings(service);
	if (!settings) {
		return false;
	}

	const char *serviceName = obs_data_get_string(settings, "service");
	if (!serviceName) {
		return false;
	}

	return managedLower.contains(QString::fromUtf8(serviceName).trimmed().toLower());
}

void SecondAudioController::onStreamingStarting(const PluginConfig &inputConfig)
{
	m_cleanupTimer.stop();

	PluginConfig cfg = inputConfig;
	cfg.clamp();

	if (!cfg.secondAudioEnabled) {
		tryDetachAndRelease();
		m_lastStatus = "Disabled";
		return;
	}

	if (cfg.secondAudioManagedOnly) {
		// Borrowed pointer (do not release).
		obs_service_t *service = obs_frontend_get_streaming_service();
		if (!isManagedService(service, cfg)) {
			tryDetachAndRelease();
			m_lastStatus = "Skipped (active service is not managed by StreamRoster)";
			blog(LOG_INFO, "[streamroster] second audio skipped: active service is not managed by StreamRoster");
			return;
		}
	}

	OBSOutputAutoRelease output = obs_frontend_get_streaming_output();
	if (!output) {
		m_lastStatus = "No streaming output available";
		blog(LOG_WARNING, "[streamroster] no streaming output available when attaching second audio track");
		return;
	}

	const char *outId = obs_output_get_id(output);
	blog(LOG_INFO, "[streamroster] streaming starting (output id = %s)", outId ? outId : "?");

	if (obs_output_active(output)) {
		m_lastStatus = "Skipped (output already active)";
		blog(LOG_WARNING, "[streamroster] streaming output already active; cannot attach second audio track");
		return;
	}

	// Leave any existing non-StreamRoster Track 2 encoder (e.g. Twitch VOD Track) alone.
	obs_encoder_t *existing = obs_output_get_audio_encoder(output, 1);
	if (existing && (!m_weakEncoder || !obs_weak_encoder_references_encoder(m_weakEncoder, existing))) {
		const char *existingName = obs_encoder_get_name(existing);
		if (!existingName || std::strcmp(existingName, kEncoderName) != 0) {
			m_lastStatus = "Skipped (built-in Track 2 already active)";
			blog(LOG_INFO, "[streamroster] index 1 already holds '%s'; leaving built-in encoder intact",
			     existingName ? existingName : "?");
			return;
		}
	}

	if (!tryDetachAndRelease()) {
		m_lastStatus = "Skipped (previous second audio encoder still stopping)";
		blog(LOG_WARNING, "[streamroster] previous second audio encoder is still active; skipping reattach");
		return;
	}

	audio_t *audio = obs_get_audio();
	if (!audio) {
		m_lastStatus = "Error: audio context unavailable";
		blog(LOG_WARNING, "[streamroster] obs_get_audio() returned null");
		return;
	}

	// mixer_idx is 0-based: Track 2 is index 1.
	const size_t mixerIdx = static_cast<size_t>(cfg.secondAudioTrack - 1);
	obs_encoder_t *enc = obs_audio_encoder_create("ffmpeg_aac", kEncoderName, nullptr, mixerIdx, nullptr);
	if (!enc) {
		m_lastStatus = "Error: failed to create AAC encoder";
		blog(LOG_WARNING, "[streamroster] failed to create ffmpeg_aac encoder for track %d",
		     cfg.secondAudioTrack);
		return;
	}

	OBSDataAutoRelease encSettings = obs_data_create();
	obs_data_set_int(encSettings, "bitrate", cfg.secondAudioBitrate);
	obs_encoder_update(enc, encSettings);
	obs_encoder_set_audio(enc, audio);

	m_weakEncoder = obs_encoder_get_weak_encoder(enc);
	m_ownsStrongRef = true;
	obs_output_set_audio_encoder(output, enc, 1);

	obs_encoder_t *verify = obs_output_get_audio_encoder(output, 1);
	if (!verify) {
		m_lastStatus = QString("Output (%1) rejected second audio track").arg(outId ? outId : "?");
		blog(LOG_WARNING, "[streamroster] attached second audio encoder, but index 1 reads back empty");
		tryDetachAndRelease();
	} else {
		m_lastStatus = QString("Active: Track %1 at %2 kbps (%3)")
				       .arg(cfg.secondAudioTrack)
				       .arg(cfg.secondAudioBitrate)
				       .arg(outId ? outId : "rtmp");
		blog(LOG_INFO, "[streamroster] attached Track %d (%d kbps) to output '%s' index 1",
		     cfg.secondAudioTrack, cfg.secondAudioBitrate, outId ? outId : "?");
	}
}

void SecondAudioController::onStreamingStopped()
{
	if (!m_weakEncoder) {
		return;
	}

	// STREAMING_STOPPED can fire before libobs clears output->active; defer until inactive.
	if (!tryDetachAndRelease()) {
		m_cleanupAttempts = 0;
		m_cleanupTimer.start();
	}
}

void SecondAudioController::shutdown()
{
	m_cleanupTimer.stop();
	if (!m_weakEncoder) {
		return;
	}
	if (!tryDetachAndRelease()) {
		blog(LOG_WARNING, "[streamroster] encoder still active at shutdown; releasing weak ref only");
		obs_weak_encoder_release(m_weakEncoder);
		m_weakEncoder = nullptr;
		m_ownsStrongRef = false;
	}
}

} // namespace streamroster
