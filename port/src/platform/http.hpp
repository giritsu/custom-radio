#pragma once

#include <atomic>
#include <cstdint>
#include <deque>
#include <map>
#include <mutex>
#include <string>

#include <curl/curl.h>

#include "base.hpp"

namespace fm {
using LogFn = void (*)(const char* fmt, ...);

namespace platform {

// A response body is read incrementally. No worker thread and no whole-body download is used:
// libcurl is paused whenever no caller is consuming its small buffered chunk queue.
class HttpConn {
public:
    HttpConn() = default;
    ~HttpConn();
    HttpConn(const HttpConn&) = delete;
    HttpConn& operator=(const HttpConn&) = delete;

    void close();
    // Opens the URL and waits for its response headers. Returns the HTTP status, or 0 on failure.
    uint32_t open(const std::wstring& url, LogFn log);
    std::wstring header(const std::wstring& name);
    std::wstring content_type();
    // Blocking read of up to n bytes. 0 = closed/error/cancelled.
    size_t read(void* dst, size_t n);

private:
    static size_t on_header(char* data, size_t size, size_t count, void* self);
    static size_t on_body(char* data, size_t size, size_t count, void* self);
    void reset();
    bool finished(CURLcode& result);

    mutable std::mutex io_;
    CURL* curl_ = nullptr;
    CURLM* multi_ = nullptr;
    curl_slist* request_headers_ = nullptr;
    std::map<std::string, std::string> headers_;
    std::deque<std::string> chunks_;
    size_t offset_ = 0;
    uint32_t status_ = 0;
    bool headers_done_ = false;
    bool done_ = false;
    bool paused_ = false;
    CURLcode result_ = CURLE_OK;
    LogFn log_ = nullptr;
    std::atomic<bool> closing_{false};
};

} // namespace platform
} // namespace fm
