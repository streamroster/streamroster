#import <Foundation/Foundation.h>

#include "http_fetch.hpp"

#include "catalog.hpp"

#include <QMetaObject>
#include <QPointer>

#include <atomic>
#include <mutex>

namespace streamroster {

namespace detail {

class AppleHttpHandle final : public HttpRequestHandle {
public:
	AppleHttpHandle(QObject *receiver, std::function<void(HttpResponse)> cb)
		: m_receiver(receiver),
		  m_callback(std::move(cb))
	{
	}

	~AppleHttpHandle() override { cancel(); }

	bool setSession(NSURLSession *session)
	{
		std::lock_guard<std::mutex> lock(m_mu);
		if (m_cancelled) {
			return false;
		}
		m_session = session;
		return true;
	}

	void cancel() override
	{
		NSURLSession *sess = nil;
		{
			std::lock_guard<std::mutex> lock(m_mu);
			m_cancelled = true;
			m_callback = nullptr;
			m_receiver.clear();
			sess = m_session;
			m_session = nil;
		}
		if (sess) {
			[sess invalidateAndCancel];
		}
	}

	bool isCancelled() const { return m_cancelled.load(); }

	void deliver(const std::shared_ptr<AppleHttpHandle> &self, HttpResponse res)
	{
		std::lock_guard<std::mutex> lock(m_mu);
		m_session = nil;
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
	__strong NSURLSession *m_session = nil;
	QPointer<QObject> m_receiver;
	std::function<void(HttpResponse)> m_callback;
};

} // namespace detail

} // namespace streamroster

@interface StreamRosterFetchDelegate : NSObject <NSURLSessionDataDelegate, NSURLSessionTaskDelegate> {
	std::shared_ptr<streamroster::detail::AppleHttpHandle> _handle;
	qint64 _maxBytes;
	QByteArray _body;
	int _httpStatus;
	bool _oversized;
	QString _redirectError;
}

- (instancetype)initWithHandle:(std::shared_ptr<streamroster::detail::AppleHttpHandle>)handle maxBytes:(qint64)maxBytes;
@end

@implementation StreamRosterFetchDelegate

- (instancetype)initWithHandle:(std::shared_ptr<streamroster::detail::AppleHttpHandle>)handle maxBytes:(qint64)maxBytes
{
	self = [super init];
	if (self) {
		_handle = std::move(handle);
		_maxBytes = maxBytes;
		_httpStatus = 0;
		_oversized = false;
	}
	return self;
}

- (void)URLSession:(NSURLSession *)session
			  task:(NSURLSessionTask *)task
willPerformHTTPRedirection:(NSHTTPURLResponse *)response
		newRequest:(NSURLRequest *)request
 completionHandler:(void (^)(NSURLRequest * _Nullable))completionHandler
{
	(void)session;
	(void)response;
	NSString *abs = request.URL.absoluteString;
	const QString nextUrl = abs ? QString::fromUtf8([abs UTF8String]) : QString();
	if (!streamroster::isPublicHttpsUrl(nextUrl)) {
		_redirectError = "Redirected URL is not a valid public HTTPS URL.";
		completionHandler(nil);
		[task cancel];
		return;
	}
	completionHandler(request);
}

- (void)URLSession:(NSURLSession *)session
		  dataTask:(NSURLSessionDataTask *)dataTask
didReceiveResponse:(NSURLResponse *)response
 completionHandler:(void (^)(NSURLSessionResponseDisposition))completionHandler
{
	(void)session;
	(void)dataTask;
	if ([response isKindOfClass:[NSHTTPURLResponse class]]) {
		_httpStatus = static_cast<int>([(NSHTTPURLResponse *)response statusCode]);
	}
	if (response.expectedContentLength > _maxBytes) {
		_oversized = true;
		completionHandler(NSURLSessionResponseCancel);
		return;
	}
	completionHandler(NSURLSessionResponseAllow);
}

- (void)URLSession:(NSURLSession *)session
		  dataTask:(NSURLSessionDataTask *)dataTask
	didReceiveData:(NSData *)data
{
	(void)session;
	if (_oversized || !data || data.length == 0) {
		return;
	}
	const qint64 incoming = static_cast<qint64>(data.length);
	if (_body.size() + incoming > _maxBytes) {
		_oversized = true;
		_body.clear();
		[dataTask cancel];
		return;
	}
	_body.append(static_cast<const char *>(data.bytes), static_cast<qsizetype>(data.length));
}

- (void)URLSession:(NSURLSession *)session
			  task:(NSURLSessionTask *)task
didCompleteWithError:(NSError *)error
{
	(void)session;
	(void)task;
	streamroster::HttpResponse res;
	res.httpStatus = _httpStatus;
	res.oversized = _oversized;
	if (!_oversized) {
		res.body = std::move(_body);
	}
	if (!_redirectError.isEmpty()) {
		res.error = _redirectError;
	} else if (error && !_oversized) {
		NSString *desc = error.localizedDescription;
		res.error = desc ? QString::fromUtf8([desc UTF8String]) : QString("Network request failed.");
	}
	if (_handle) {
		auto h = std::move(_handle);
		h->deliver(h, std::move(res));
	}
}

@end

namespace streamroster {

std::shared_ptr<HttpRequestHandle> startHttpsGet(
	QObject *receiver,
	const HttpRequestOptions &options,
	std::function<void(HttpResponse)> callback)
{
	auto handle = std::make_shared<detail::AppleHttpHandle>(receiver, std::move(callback));

	@autoreleasepool {
		const QByteArray urlUtf8 = options.url.toUtf8();
		NSString *nsUrlStr = [NSString stringWithUTF8String:urlUtf8.constData()];
		NSURL *nsUrl = nsUrlStr ? [NSURL URLWithString:nsUrlStr] : nil;
		if (!nsUrl) {
			HttpResponse err;
			err.error = "Invalid catalog URL.";
			handle->deliver(handle, std::move(err));
			return handle;
		}

		NSURLSessionConfiguration *cfg = [NSURLSessionConfiguration ephemeralSessionConfiguration];
		cfg.timeoutIntervalForRequest = static_cast<NSTimeInterval>(options.timeoutMs) / 1000.0;
		cfg.timeoutIntervalForResource = static_cast<NSTimeInterval>(options.timeoutMs) / 1000.0 + 5.0;
		cfg.requestCachePolicy = NSURLRequestReloadIgnoringLocalCacheData;

		StreamRosterFetchDelegate *delegate =
			[[StreamRosterFetchDelegate alloc] initWithHandle:handle maxBytes:options.maxBytes];
		NSURLSession *session = [NSURLSession sessionWithConfiguration:cfg delegate:delegate delegateQueue:nil];

		NSMutableURLRequest *req = [NSMutableURLRequest requestWithURL:nsUrl];
		req.HTTPMethod = @"GET";
		[req setValue:@"application/json" forHTTPHeaderField:@"Accept"];
		if (!options.userAgent.isEmpty()) {
			const QByteArray uaUtf8 = options.userAgent.toUtf8();
			NSString *nsUa = [NSString stringWithUTF8String:uaUtf8.constData()];
			if (nsUa) {
				[req setValue:nsUa forHTTPHeaderField:@"User-Agent"];
			}
		}

		if (!handle->setSession(session)) {
			[session invalidateAndCancel];
			return handle;
		}

		NSURLSessionDataTask *task = [session dataTaskWithRequest:req];
		[task resume];
		[session finishTasksAndInvalidate];
	}

	return handle;
}

} // namespace streamroster
