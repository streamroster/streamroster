#pragma once

#include <QByteArray>
#include <QObject>
#include <QString>

#include <functional>
#include <memory>

namespace streamroster {

struct HttpResponse {
	int httpStatus = 0;
	QByteArray body;
	QString error;
	bool oversized = false;
};

struct HttpRequestOptions {
	QString url;
	QString userAgent;
	int timeoutMs = 10000;
	qint64 maxBytes = 2 * 1024 * 1024;
};

class HttpRequestHandle {
public:
	virtual ~HttpRequestHandle() = default;
	virtual void cancel() = 0;
};

// Starts an async HTTPS GET request and invokes callback on receiver's Qt thread.
std::shared_ptr<HttpRequestHandle> startHttpsGet(
	QObject *receiver,
	const HttpRequestOptions &options,
	std::function<void(HttpResponse)> callback);

} // namespace streamroster
