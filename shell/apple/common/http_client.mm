/*
	Copyright 2022 flyinghead
	Portions Copyright 2026 The Hollycast Authors

	This file is part of Flycast.

	Flycast is free software: you can redistribute it and/or modify
	it under the terms of the GNU General Public License as published by
	the Free Software Foundation, either version 2 of the License, or
	(at your option) any later version.

	Flycast is distributed in the hope that it will be useful,
	but WITHOUT ANY WARRANTY; without even the implied warranty of
	MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
	GNU General Public License for more details.

	You should have received a copy of the GNU General Public License
	along with Flycast.  If not, see <https://www.gnu.org/licenses/>.
*/
#import <Foundation/Foundation.h>
#include "oslib/http_client.h"
#include "stdclass.h"
#include <condition_variable>
#include <memory>
#include <mutex>

struct BoundedGetResult {
	std::mutex mutex;
	std::condition_variable changed;
	bool done = false;
	bool tooLarge = false;
	bool transportFailed = false;
	int status = 500;
	std::vector<u8> bytes;
	http::Headers headers;
};

@interface BoundedGetDelegate : NSObject<NSURLSessionDataDelegate> {
@public
	std::shared_ptr<BoundedGetResult> result;
	size_t limit;
	bool followRedirects;
}
@end

@implementation BoundedGetDelegate
- (void)URLSession:(NSURLSession *)session task:(NSURLSessionTask *)task
	willPerformHTTPRedirection:(NSHTTPURLResponse *)response newRequest:(NSURLRequest *)request
	completionHandler:(void (^)(NSURLRequest *))completionHandler
{
	completionHandler(followRedirects ? request : nil);
}
- (void)URLSession:(NSURLSession *)session dataTask:(NSURLSessionDataTask *)task
	didReceiveResponse:(NSURLResponse *)response completionHandler:(void (^)(NSURLSessionResponseDisposition))completionHandler
{
	std::lock_guard<std::mutex> lock(result->mutex);
	if ([response isKindOfClass:[NSHTTPURLResponse class]]) {
		NSHTTPURLResponse *reply = (NSHTTPURLResponse *)response;
		result->status = (int)reply.statusCode;
		for (NSString *key in reply.allHeaderFields) {
			std::string name([key UTF8String]);
			string_tolower(name);
			result->headers.emplace_back(name, [[reply.allHeaderFields[key] description] UTF8String]);
		}
		if (limit != http::unlimitedBody && reply.expectedContentLength >= 0
				&& static_cast<unsigned long long>(reply.expectedContentLength) > limit) {
			result->tooLarge = true;
			completionHandler(NSURLSessionResponseCancel);
			return;
		}
	}
	completionHandler(NSURLSessionResponseAllow);
}
- (void)URLSession:(NSURLSession *)session dataTask:(NSURLSessionDataTask *)task didReceiveData:(NSData *)data
{
	std::lock_guard<std::mutex> lock(result->mutex);
	if (result->tooLarge) return;
	if (data.length > limit - result->bytes.size()) {
		result->tooLarge = true;
		result->bytes.clear();
		[task cancel];
		return;
	}
	if (data.length != 0) {
		const auto *begin = (const u8 *)data.bytes;
		result->bytes.insert(result->bytes.end(), begin, begin + data.length);
	}
}
- (void)URLSession:(NSURLSession *)session task:(NSURLSessionTask *)task didCompleteWithError:(NSError *)error
{
	std::lock_guard<std::mutex> lock(result->mutex);
	if (error != nil && !result->tooLarge) { result->status = 500; result->transportFailed = true; }
	result->done = true;
	result->changed.notify_all();
}
@end

#ifdef HOLLYCAST_HAVE_WEBRTC
@interface StatusOnlyPostDelegate : NSObject<NSURLSessionDataDelegate> {
@public
	std::mutex mutex;
	std::condition_variable changed;
	bool done;
	int status;
}
@end

@implementation StatusOnlyPostDelegate
- (void)URLSession:(NSURLSession *)session task:(NSURLSessionTask *)task
	willPerformHTTPRedirection:(NSHTTPURLResponse *)response newRequest:(NSURLRequest *)request
	completionHandler:(void (^)(NSURLRequest *))completionHandler
{
	completionHandler(nil);
}
- (void)URLSession:(NSURLSession *)session dataTask:(NSURLSessionDataTask *)task
	didReceiveResponse:(NSURLResponse *)response completionHandler:(void (^)(NSURLSessionResponseDisposition))completionHandler
{
	{
		std::lock_guard<std::mutex> lock(mutex);
		if ([response isKindOfClass:[NSHTTPURLResponse class]])
			status = static_cast<int>(((NSHTTPURLResponse *)response).statusCode);
		done = true;
		changed.notify_one();
	}
	completionHandler(NSURLSessionResponseCancel);
}
- (void)URLSession:(NSURLSession *)session task:(NSURLSessionTask *)task didCompleteWithError:(NSError *)error
{
	std::lock_guard<std::mutex> lock(mutex);
	done = true;
	changed.notify_one();
}
@end
#endif

namespace http {

#ifdef HOLLYCAST_HAVE_WEBRTC
int postNoReplyPlatform(const std::string& url, const std::string& payload, int timeoutMs)
{
	@autoreleasepool {
		NSString *urlString = [NSString stringWithUTF8String:url.c_str()];
		NSURL *endpoint = urlString == nil ? nil : [NSURL URLWithString:urlString];
		if (endpoint == nil)
			return 0;
		NSMutableURLRequest *request = [NSMutableURLRequest requestWithURL:endpoint];
		request.HTTPMethod = @"POST";
		request.HTTPBody = [NSData dataWithBytes:payload.data() length:payload.size()];
		[request setValue:@"text/plain" forHTTPHeaderField:@"Content-Type"];
		[request setValue:[NSString stringWithUTF8String:getUserAgent().c_str()] forHTTPHeaderField:@"User-Agent"];

		NSURLSessionConfiguration *config = [NSURLSessionConfiguration ephemeralSessionConfiguration];
		config.HTTPShouldSetCookies = NO;
		config.URLCredentialStorage = nil;
		config.timeoutIntervalForRequest = timeoutMs / 1000.0;
		config.timeoutIntervalForResource = timeoutMs / 1000.0;
		StatusOnlyPostDelegate *delegate = [StatusOnlyPostDelegate new];
		NSURLSession *session = [NSURLSession sessionWithConfiguration:config delegate:delegate delegateQueue:nil];
		NSURLSessionDataTask *task = [session dataTaskWithRequest:request];
		[task resume];
		std::unique_lock<std::mutex> lock(delegate->mutex);
		const bool completed = delegate->changed.wait_for(lock, std::chrono::milliseconds(timeoutMs),
			[&] { return delegate->done; });
		const int status = completed ? delegate->status : 0;
		lock.unlock();
		[session invalidateAndCancel];
#if !__has_feature(objc_arc)
		[delegate release];
#endif
		return status;
	}
}
#endif

static int getImpl(const std::string& url, std::vector<u8>& content, const Headers *reqHeaders, Headers *respHeaders,
		int timeoutMs, const std::atomic<bool> *cancelled, size_t maxBodyBytes, bool followRedirects)
{
	content.clear();
	if (cancelled && cancelled->load()) return 499;
	NSString *nsurl = [NSString stringWithCString:url.c_str() 
                                         encoding:[NSString defaultCStringEncoding]];
    NSString *userAgent = [NSString stringWithCString:getUserAgent().c_str()
                                             encoding:[NSString defaultCStringEncoding]];
	NSMutableURLRequest *urlRequest = [NSMutableURLRequest requestWithURL:[NSURL URLWithString:nsurl]];
	[urlRequest setValue:userAgent forHTTPHeaderField:@"User-Agent"];
    if (reqHeaders != nullptr)
    {
        for (const auto& [ name, value ] : *reqHeaders)
        {
            NSString *nsname = [NSString stringWithCString:name.c_str()
                                                  encoding:[NSString defaultCStringEncoding]];
            NSString *nsvalue = [NSString stringWithCString:value.c_str()
                                                   encoding:[NSString defaultCStringEncoding]];
            [urlRequest setValue:nsvalue forHTTPHeaderField:nsname];
        }
    }
    if (timeoutMs > 0)
        [urlRequest setTimeoutInterval:timeoutMs / 1000.0];
	if (maxBodyBytes != unlimitedBody) {
		auto result = std::make_shared<BoundedGetResult>();
		BoundedGetDelegate *delegate = [BoundedGetDelegate new];
		delegate->result = result;
		delegate->limit = maxBodyBytes;
		delegate->followRedirects = followRedirects;
		NSURLSession *session = [NSURLSession sessionWithConfiguration:[NSURLSessionConfiguration defaultSessionConfiguration]
			delegate:delegate delegateQueue:nil];
#if !__has_feature(objc_arc)
		[delegate release]; // The session retains its delegate until invalidated.
#endif
		NSURLSessionDataTask *task = [session dataTaskWithRequest:urlRequest];
		[task resume];
		const auto deadline = timeoutMs > 0 ? std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs)
			: std::chrono::steady_clock::time_point::max();
		std::unique_lock<std::mutex> lock(result->mutex);
		bool timedOut = false;
		while (!result->done) {
			result->changed.wait_for(lock, std::chrono::milliseconds(25));
			if ((cancelled && cancelled->load()) || std::chrono::steady_clock::now() >= deadline) {
				timedOut = !(cancelled && cancelled->load());
				lock.unlock();
				if (!followRedirects) {
					[session invalidateAndCancel];
					return timedOut ? 408 : 499;
				}
				[task cancel];
				lock.lock();
				while (!result->done) result->changed.wait(lock);
				break;
			}
		}
		if (result->tooLarge) { content.clear(); lock.unlock(); [session invalidateAndCancel]; return bodyTooLarge; }
		if (cancelled && cancelled->load()) { lock.unlock(); [session finishTasksAndInvalidate]; return 499; }
		if (timedOut) { lock.unlock(); [session finishTasksAndInvalidate]; return 408; }
		if (!result->transportFailed) content = std::move(result->bytes);
		if (respHeaders) *respHeaders = std::move(result->headers);
		const int status = result->status;
		lock.unlock();
		[session finishTasksAndInvalidate];
		return status;
	}
	if (cancelled != nullptr) {
		struct Result {
			std::mutex mutex;
			std::condition_variable changed;
			bool done = false;
			int status = 500;
			std::vector<u8> bytes;
			Headers headers;
		};
		auto result = std::make_shared<Result>();
		NSURLSessionDataTask *task = [[NSURLSession sharedSession] dataTaskWithRequest:urlRequest
			completionHandler:^(NSData *data, NSURLResponse *response, NSError *error) {
				std::lock_guard<std::mutex> lock(result->mutex);
				if (error == nil && [response isKindOfClass:[NSHTTPURLResponse class]]) {
					NSHTTPURLResponse *reply = (NSHTTPURLResponse *)response;
					result->status = (int)reply.statusCode;
					if (data.length != 0) result->bytes.assign((const u8 *)data.bytes, (const u8 *)data.bytes + data.length);
					for (NSString *key in reply.allHeaderFields) {
						std::string name([key UTF8String]);
						string_tolower(name);
						result->headers.emplace_back(name, [[reply.allHeaderFields[key] description] UTF8String]);
					}
				}
				result->done = true;
				result->changed.notify_one();
			}];
		[task resume];
		std::unique_lock<std::mutex> lock(result->mutex);
		while (!result->done) {
			result->changed.wait_for(lock, std::chrono::milliseconds(25));
			if (cancelled->load()) [task cancel];
		}
		if (cancelled->load()) {
			content.clear();
			return 499;
		}
		content = std::move(result->bytes);
		if (respHeaders) *respHeaders = std::move(result->headers);
		return result->status;
	}
	NSURLResponse *response = nil;
	NSError *error = nil;
	NSData *data = [NSURLConnection sendSynchronousRequest:urlRequest
                                         returningResponse:&response
                                                     error:&error];
	if (error != nil)
		return 500;

	NSHTTPURLResponse *httpResponse = (NSHTTPURLResponse *)response;
	if (respHeaders != nullptr)
	{
		NSDictionary *headers = httpResponse.allHeaderFields;
		NSEnumerator *enumerator = [headers keyEnumerator];
		id key;
		while ((key = [enumerator nextObject]))
		{
			std::string strkey([key UTF8String]);
			string_tolower(strkey);
			std::string strvalue([[headers objectForKey:key] UTF8String]);
			respHeaders->emplace_back(strkey, strvalue);
		}
	}
		
	content.clear();
	content.insert(content.begin(), (const u8 *)[data bytes], (const u8 *)[data bytes] + [data length]);
	
	return [httpResponse statusCode];
}

int get(const std::string& url, std::vector<u8>& content, const Headers *reqHeaders, Headers *respHeaders,
		int timeoutMs, const std::atomic<bool> *cancelled, size_t maxBodyBytes)
{
	return getImpl(url, content, reqHeaders, respHeaders, timeoutMs, cancelled, maxBodyBytes, true);
}

#ifdef HOLLYCAST_HAVE_WEBRTC
int getRoomSignalPlatform(const std::string& url, std::vector<u8>& content, const std::atomic<bool>& cancelled,
		int timeoutMs, size_t maxBodyBytes)
{
	@autoreleasepool {
		return getImpl(url, content, nullptr, nullptr, timeoutMs, &cancelled, maxBodyBytes, false);
	}
}
#endif

int post(const std::string& url, const char *payload, const char *contentType, std::vector<u8>& reply)
{
	NSString *nsurl = [NSString stringWithCString:url.c_str() 
                                         encoding:[NSString defaultCStringEncoding]];
    NSString *userAgent = [NSString stringWithCString:getUserAgent().c_str()
                                             encoding:[NSString defaultCStringEncoding]];
	NSMutableURLRequest *request = [NSMutableURLRequest requestWithURL:[NSURL URLWithString:nsurl]];
	[request setHTTPMethod:@"POST"];
	[request setCachePolicy:NSURLRequestReloadIgnoringLocalCacheData];
	[request setHTTPShouldHandleCookies:NO];
	
	size_t payloadSize = strlen(payload);
	[request setHTTPBody:[NSData dataWithBytes:payload length:payloadSize]];
	NSString *postLength = [NSString stringWithFormat:@"%ld", (unsigned long)payloadSize];
    [request setValue:postLength forHTTPHeaderField:@"Content-Length"];
    NSString *nscontentType = contentType != nullptr ? [NSString stringWithCString:contentType 
                                         encoding:[NSString defaultCStringEncoding]]
    	: @"application/x-www-form-urlencoded";
    [request setValue:nscontentType forHTTPHeaderField:@"Content-Type"];
	[request setValue:userAgent forHTTPHeaderField:@"User-Agent"];
    
	NSURLResponse *response = nil;
	NSError *error = nil;
	NSData *data = [NSURLConnection sendSynchronousRequest:request
                          returningResponse:&response
                                      error:&error];
	if (error != nil)
		return 500;

	NSHTTPURLResponse *httpResponse = (NSHTTPURLResponse *)response; 
		
	reply.clear();
	reply.insert(reply.begin(), (const u8 *)[data bytes], (const u8 *)[data bytes] + [data length]);

	return [httpResponse statusCode];
}

int post(const std::string& url, const std::vector<PostField>& fields)
{
	NSString *nsurl = [NSString stringWithCString:url.c_str() 
                                         encoding:[NSString defaultCStringEncoding]];
    NSString *userAgent = [NSString stringWithCString:getUserAgent().c_str()
                                             encoding:[NSString defaultCStringEncoding]];
	NSMutableURLRequest *request = [NSMutableURLRequest requestWithURL:[NSURL URLWithString:nsurl]];
	[request setHTTPMethod:@"POST"];
	[request setCachePolicy:NSURLRequestReloadIgnoringLocalCacheData];
	[request setHTTPShouldHandleCookies:NO];

	NSString *boundary = @"----flycast-boundary-7192397596";
	NSString *contentType = [NSString stringWithFormat:@"multipart/form-data; boundary=%@", boundary];
	[request setValue:contentType forHTTPHeaderField: @"Content-Type"];
	[request setValue:userAgent forHTTPHeaderField:@"User-Agent"];
	
	NSMutableData *body = [NSMutableData data];
	for (const PostField& field : fields)
	{
        NSString *value = [NSString stringWithCString:field.value.c_str() 
                                         encoding:[NSString defaultCStringEncoding]];
		[body appendData:[[NSString stringWithFormat:@"--%@\r\n", boundary] dataUsingEncoding:NSUTF8StringEncoding]];
		[body appendData:[[NSString stringWithFormat:@"Content-Disposition: form-data; name=\"%@\"", [NSString stringWithCString:field.name.c_str() 
                                         encoding:[NSString defaultCStringEncoding]]] dataUsingEncoding:NSUTF8StringEncoding]];
        if (!field.contentType.empty())
        {
	        [body appendData:[[NSString stringWithFormat:@"; filename=\"%@\"\r\n", [value lastPathComponent]] dataUsingEncoding:NSUTF8StringEncoding]];
	        [body appendData:[[NSString stringWithFormat:@"Content-Type: %@", [NSString stringWithCString:field.contentType.c_str() 
                                         encoding:[NSString defaultCStringEncoding]]] dataUsingEncoding:NSUTF8StringEncoding]];
        }
        [body appendData:[@"\r\n\r\n" dataUsingEncoding:NSUTF8StringEncoding]];
        
        if (field.contentType.empty())
        {
	        [body appendData:[value dataUsingEncoding:NSUTF8StringEncoding]];
        }
        else
        {
        	NSError* error = nil;
			NSData *filedata = [NSData dataWithContentsOfFile:value options:0 error:&error];
			if (error != nil)
				return 500;
	        [body appendData:filedata];
        }
        [body appendData:[@"\r\n" dataUsingEncoding:NSUTF8StringEncoding]];
	}
	[body appendData:[[NSString stringWithFormat:@"--%@--\r\n", boundary] dataUsingEncoding:NSUTF8StringEncoding]];
	
	[request setHTTPBody:body];
	NSString *postLength = [NSString stringWithFormat:@"%ld", (unsigned long)[body length]];
    [request setValue:postLength forHTTPHeaderField:@"Content-Length"];
    
	NSURLResponse *response = nil;
	NSError *error = nil;
	[NSURLConnection sendSynchronousRequest:request
                          returningResponse:&response
                                      error:&error];
	if (error != nil)
		return 500;

	NSHTTPURLResponse *httpResponse = (NSHTTPURLResponse *)response; 
	return [httpResponse statusCode];
}

void init() {
}

void term() {
}

}
