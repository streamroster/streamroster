#include "http_fetch.hpp"

#include "catalog.hpp"

#include <QMetaObject>
#include <QPointer>
#include <QUrl>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <winhttp.h>

#include <atomic>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace streamroster {

namespace {

QString formatWinHttpError(DWORD code)
{
	wchar_t *buf = nullptr;
	const HMODULE winhttpMod = GetModuleHandleW(L"winhttp.dll");
	DWORD flags = FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_IGNORE_INSERTS | FORMAT_MESSAGE_FROM_SYSTEM;
	if (winhttpMod) {
		flags |= FORMAT_MESSAGE_FROM_HMODULE;
	}

	const DWORD len = FormatMessageW(flags, winhttpMod, code, 0, reinterpret_cast<LPWSTR>(&buf), 0, nullptr);
	if (len == 0 || !buf) {
		return QString("WinHTTP error %1").arg(static_cast<unsigned long>(code));
	}
	QString msg = QString::fromWCharArray(buf, static_cast<qsizetype>(len)).trimmed();
	LocalFree(buf);
	return msg;
}

class WinHttpHandle final : public HttpRequestHandle {
public:
	WinHttpHandle(QObject *receiver, std::function<void(HttpResponse)> cb)
		: m_receiver(receiver),
		  m_callback(std::move(cb))
	{
	}

	~WinHttpHandle() override { closeHandles(); }

	bool attachHandles(HINTERNET sess, HINTERNET conn, HINTERNET req)
	{
		std::lock_guard<std::mutex> lock(m_mu);
		if (m_cancelled) {
			return false;
		}
		m_session = sess;
		m_connect = conn;
		m_request = req;
		return true;
	}

	void closeHandles()
	{
		HINTERNET req = nullptr;
		HINTERNET conn = nullptr;
		HINTERNET sess = nullptr;
		{
			std::lock_guard<std::mutex> lock(m_mu);
			req = m_request;
			m_request = nullptr;
			conn = m_connect;
			m_connect = nullptr;
			sess = m_session;
			m_session = nullptr;
		}
		if (req) {
			WinHttpCloseHandle(req);
		}
		if (conn) {
			WinHttpCloseHandle(conn);
		}
		if (sess) {
			WinHttpCloseHandle(sess);
		}
	}

	void cancel() override
	{
		{
			std::lock_guard<std::mutex> lock(m_mu);
			m_cancelled = true;
			m_callback = nullptr;
			m_receiver.clear();
		}
		closeHandles();
	}

	bool isCancelled() const { return m_cancelled.load(); }

	void deliver(const std::shared_ptr<WinHttpHandle> &self, HttpResponse res)
	{
		closeHandles();
		std::lock_guard<std::mutex> lock(m_mu);
		if (m_cancelled || !m_receiver || !m_callback) {
			return;
		}
		QPointer<QObject> target = m_receiver;
		auto cb = std::move(m_callback);
		m_callback = nullptr;
		QMetaObject::invokeMethod(
			target.data(),
			[target, self, cb = std::move(cb), res = std::move(res)]() mutable {
				if (target && !self->isCancelled() && cb) {
					cb(std::move(res));
				}
			},
			Qt::QueuedConnection);
	}

private:
	std::mutex m_mu;
	std::atomic<bool> m_cancelled{false};
	HINTERNET m_session = nullptr;
	HINTERNET m_connect = nullptr;
	HINTERNET m_request = nullptr;
	QPointer<QObject> m_receiver;
	std::function<void(HttpResponse)> m_callback;
};

void runWinHttpRequest(std::shared_ptr<WinHttpHandle> handle, HttpRequestOptions options)
{
	HttpResponse res;

	const QUrl parsed(options.url);
	const std::wstring host = parsed.host().toStdWString();
	const INTERNET_PORT port = static_cast<INTERNET_PORT>(parsed.port(443));
	QString path = parsed.path(QUrl::FullyEncoded);
	if (path.isEmpty()) {
		path = "/";
	}
	if (parsed.hasQuery()) {
		path += "?" + parsed.query(QUrl::FullyEncoded);
	}
	const std::wstring target = path.toStdWString();
	const std::wstring ua = options.userAgent.toStdWString();

	HINTERNET sess = WinHttpOpen(ua.c_str(), WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME,
				     WINHTTP_NO_PROXY_BYPASS, 0);
	if (!sess) {
		sess = WinHttpOpen(ua.c_str(), WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME,
				   WINHTTP_NO_PROXY_BYPASS, 0);
	}
	if (!sess) {
		res.error = formatWinHttpError(GetLastError());
		handle->deliver(handle, std::move(res));
		return;
	}

	WinHttpSetTimeouts(sess, options.timeoutMs, options.timeoutMs, options.timeoutMs, options.timeoutMs);

	DWORD redirectPolicy = WINHTTP_OPTION_REDIRECT_POLICY_DISALLOW_HTTPS_TO_HTTP;
	WinHttpSetOption(sess, WINHTTP_OPTION_REDIRECT_POLICY, &redirectPolicy, sizeof(redirectPolicy));

	HINTERNET conn = WinHttpConnect(sess, host.c_str(), port, 0);
	if (!conn) {
		res.error = formatWinHttpError(GetLastError());
		WinHttpCloseHandle(sess);
		handle->deliver(handle, std::move(res));
		return;
	}

	HINTERNET req = WinHttpOpenRequest(conn, L"GET", target.c_str(), nullptr, WINHTTP_NO_REFERER,
					   WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE);
	if (!req) {
		res.error = formatWinHttpError(GetLastError());
		WinHttpCloseHandle(conn);
		WinHttpCloseHandle(sess);
		handle->deliver(handle, std::move(res));
		return;
	}

	if (!handle->attachHandles(sess, conn, req)) {
		WinHttpCloseHandle(req);
		WinHttpCloseHandle(conn);
		WinHttpCloseHandle(sess);
		return;
	}

	const wchar_t *headers = L"Accept: application/json\r\n";
	if (!WinHttpSendRequest(req, headers, static_cast<DWORD>(-1), WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
	    !WinHttpReceiveResponse(req, nullptr)) {
		if (!handle->isCancelled()) {
			res.error = formatWinHttpError(GetLastError());
			handle->deliver(handle, std::move(res));
		}
		return;
	}

	// Reject any redirect that left public HTTPS.
	DWORD urlBytes = 0;
	WinHttpQueryOption(req, WINHTTP_OPTION_URL, nullptr, &urlBytes);
	if (GetLastError() == ERROR_INSUFFICIENT_BUFFER && urlBytes > 0 && urlBytes <= 16384) {
		std::vector<wchar_t> urlBuf(urlBytes / sizeof(wchar_t) + 1, L'\0');
		if (WinHttpQueryOption(req, WINHTTP_OPTION_URL, urlBuf.data(), &urlBytes)) {
			const QString finalUrl = QString::fromWCharArray(urlBuf.data());
			if (!isPublicHttpsUrl(finalUrl)) {
				res.error = "Redirected URL is not a valid public HTTPS URL.";
				handle->deliver(handle, std::move(res));
				return;
			}
		}
	}

	DWORD statusCode = 0;
	DWORD statusSize = sizeof(statusCode);
	if (!WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
				 WINHTTP_HEADER_NAME_BY_INDEX, &statusCode, &statusSize, WINHTTP_NO_HEADER_INDEX)) {
		if (!handle->isCancelled()) {
			res.error = formatWinHttpError(GetLastError());
			handle->deliver(handle, std::move(res));
		}
		return;
	}
	res.httpStatus = static_cast<int>(statusCode);
	if (res.httpStatus != 200) {
		if (!handle->isCancelled()) {
			handle->deliver(handle, std::move(res));
		}
		return;
	}

	std::vector<char> chunk(16384);
	while (!handle->isCancelled()) {
		DWORD available = 0;
		if (!WinHttpQueryDataAvailable(req, &available)) {
			if (!handle->isCancelled()) {
				res.error = formatWinHttpError(GetLastError());
			}
			break;
		}
		if (available == 0) {
			break;
		}
		const DWORD toRead = available > chunk.size() ? static_cast<DWORD>(chunk.size()) : available;
		DWORD bytesRead = 0;
		if (!WinHttpReadData(req, chunk.data(), toRead, &bytesRead)) {
			if (!handle->isCancelled()) {
				res.error = formatWinHttpError(GetLastError());
			}
			break;
		}
		if (bytesRead == 0) {
			break;
		}
		if (res.body.size() + static_cast<qint64>(bytesRead) > options.maxBytes) {
			res.oversized = true;
			res.body.clear();
			break;
		}
		res.body.append(chunk.data(), static_cast<qsizetype>(bytesRead));
	}

	if (!handle->isCancelled()) {
		handle->deliver(handle, std::move(res));
	}
}

} // namespace

std::shared_ptr<HttpRequestHandle> startHttpsGet(
	QObject *receiver,
	const HttpRequestOptions &options,
	std::function<void(HttpResponse)> callback)
{
	auto handle = std::make_shared<WinHttpHandle>(receiver, std::move(callback));
	std::thread(runWinHttpRequest, handle, options).detach();
	return handle;
}

} // namespace streamroster
