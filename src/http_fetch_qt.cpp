#include "http_fetch.hpp"

#include "catalog.hpp"

#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPointer>
#include <QUrl>

namespace streamroster {

namespace {

class QtHttpHandle final : public HttpRequestHandle {
public:
	QtHttpHandle(QObject *receiver, const HttpRequestOptions &options, std::function<void(HttpResponse)> cb)
		: m_receiver(receiver),
		  m_maxBytes(options.maxBytes),
		  m_callback(std::move(cb))
	{
		m_nam = new QNetworkAccessManager();

		QNetworkRequest req{QUrl(options.url)};
		req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
		req.setTransferTimeout(options.timeoutMs);
		if (!options.userAgent.isEmpty()) {
			req.setHeader(QNetworkRequest::UserAgentHeader, options.userAgent);
		}
		req.setRawHeader("Accept", "application/json");

		m_reply = m_nam->get(req);
	}

	~QtHttpHandle() override { cleanup(); }

	void wire(const std::shared_ptr<QtHttpHandle> &self)
	{
		if (!m_reply) {
			return;
		}
		QObject::connect(m_reply, &QIODevice::readyRead, m_reply, [self]() { self->onReadyRead(); });
		QObject::connect(m_reply, &QNetworkReply::downloadProgress, m_reply,
				 [self](qint64 recvd, qint64 total) { self->onDownloadProgress(recvd, total); });
		QObject::connect(m_reply, &QNetworkReply::finished, m_reply, [self]() { self->onFinished(); });
	}

	void cancel() override
	{
		m_cancelled = true;
		m_callback = nullptr;
		m_receiver.clear();
		cleanup();
	}

private:
	void cleanup()
	{
		if (m_reply) {
			m_reply->disconnect();
			m_reply->abort();
			m_reply->deleteLater();
			m_reply.clear();
		}
		if (m_nam) {
			m_nam->deleteLater();
			m_nam.clear();
		}
		m_buffer.clear();
	}

	void onReadyRead()
	{
		if (m_cancelled || !m_reply || m_oversized) {
			return;
		}
		const QByteArray chunk = m_reply->readAll();
		if (m_buffer.size() + chunk.size() > m_maxBytes) {
			m_oversized = true;
			m_buffer.clear();
			m_reply->abort();
			return;
		}
		m_buffer.append(chunk);
	}

	void onDownloadProgress(qint64 recvd, qint64 total)
	{
		if (m_cancelled || !m_reply || m_oversized) {
			return;
		}
		if (recvd > m_maxBytes || total > m_maxBytes) {
			m_oversized = true;
			m_buffer.clear();
			m_reply->abort();
		}
	}

	void onFinished()
	{
		if (m_cancelled || !m_reply) {
			cleanup();
			return;
		}

		QNetworkReply *reply = m_reply;
		m_reply.clear();

		if (!m_oversized) {
			const QByteArray tail = reply->readAll();
			if (m_buffer.size() + tail.size() > m_maxBytes) {
				m_oversized = true;
				m_buffer.clear();
			} else {
				m_buffer.append(tail);
			}
		}

		HttpResponse res;
		res.httpStatus = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
		res.oversized = m_oversized;

		const QString finalUrl = reply->url().toString();
		const QNetworkReply::NetworkError netErr = reply->error();
		const QString netErrStr = reply->errorString();
		if (!m_oversized) {
			res.body = std::move(m_buffer);
		}
		m_buffer.clear();

		reply->deleteLater();
		if (m_nam) {
			m_nam->deleteLater();
			m_nam.clear();
		}

		if (!m_oversized && netErr != QNetworkReply::NoError) {
			res.error = netErrStr;
		} else if (!m_oversized && !finalUrl.isEmpty() && !isPublicHttpsUrl(finalUrl)) {
			res.error = "Redirected URL is not a valid public HTTPS URL.";
			res.body.clear();
		}

		if (!m_cancelled && m_receiver && m_callback) {
			auto cb = std::move(m_callback);
			m_callback = nullptr;
			cb(std::move(res));
		}
	}

	QPointer<QObject> m_receiver;
	QPointer<QNetworkAccessManager> m_nam;
	QPointer<QNetworkReply> m_reply;
	QByteArray m_buffer;
	qint64 m_maxBytes = 0;
	bool m_oversized = false;
	bool m_cancelled = false;
	std::function<void(HttpResponse)> m_callback;
};

} // namespace

std::shared_ptr<HttpRequestHandle> startHttpsGet(
	QObject *receiver,
	const HttpRequestOptions &options,
	std::function<void(HttpResponse)> callback)
{
	auto handle = std::make_shared<QtHttpHandle>(receiver, options, std::move(callback));
	handle->wire(handle);
	return handle;
}

} // namespace streamroster
