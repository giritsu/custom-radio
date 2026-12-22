#include "http.hpp"

#include <curl/curl.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstring>

namespace fm::platform {
namespace {

void initialize_curl()
{
    static std::once_flag once;
    std::call_once(once, [] { curl_global_init(CURL_GLOBAL_DEFAULT); });
}

std::string lower(std::string s)
{
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

void trim(std::string& s)
{
    const size_t first = s.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) { s.clear(); return; }
    const size_t last = s.find_last_not_of(" \t\r\n");
    s = s.substr(first, last - first + 1);
}

std::wstring header_text(const std::string& s)
{
    try { return widen(s); }
    catch (const std::range_error&) {
        std::wstring out;
        out.reserve(s.size());
        for (const unsigned char c : s) out.push_back(c < 0x80 ? static_cast<wchar_t>(c) : L'\uFFFD');
        return out;
    }
}

} // namespace

HttpConn::~HttpConn() { close(); }

void HttpConn::reset()
{
    if (multi_ && curl_) curl_multi_remove_handle(multi_, curl_);
    if (curl_) curl_easy_cleanup(curl_);
    if (multi_) curl_multi_cleanup(multi_);
    if (request_headers_) curl_slist_free_all(request_headers_);
    curl_ = nullptr;
    multi_ = nullptr;
    request_headers_ = nullptr;
    headers_.clear();
    chunks_.clear();
    offset_ = 0;
    status_ = 0;
    headers_done_ = false;
    done_ = false;
    paused_ = false;
    result_ = CURLE_OK;
}

void HttpConn::close()
{
    closing_.store(true, std::memory_order_release);
    std::lock_guard<std::mutex> lock(io_);
    reset();
}

size_t HttpConn::on_header(char* data, size_t size, size_t count, void* self)
{
    auto& http = *static_cast<HttpConn*>(self);
    const size_t bytes = size * count;
    try {
        std::string line(data, bytes);
        if (line.rfind("HTTP/", 0) == 0 || line.rfind("ICY ", 0) == 0) {
            http.status_ = 0;
            http.headers_done_ = false;
            http.headers_.clear();
        } else if (line == "\r\n" || line == "\n") {
            long code = 0, redirs = 0;
            if (http.curl_) {
                curl_easy_getinfo(http.curl_, CURLINFO_RESPONSE_CODE, &code);
                curl_easy_getinfo(http.curl_, CURLINFO_REDIRECT_COUNT, &redirs);
            }
            const bool redirecting = (code == 301 || code == 302 || code == 303 || code == 307 || code == 308) &&
                                     http.headers_.count("location") && redirs < 5;
            if (!redirecting) {
                http.headers_done_ = true;
                // A perform call can otherwise consume an unbounded radio stream before open returns.
                if (http.curl_ && curl_easy_pause(http.curl_, CURLPAUSE_RECV) == CURLE_OK) http.paused_ = true;
            }
        } else {
            const size_t colon = line.find(':');
            if (colon != std::string::npos) {
                std::string key = lower(line.substr(0, colon));
                std::string value = line.substr(colon + 1);
                trim(key);
                trim(value);
                http.headers_[key] = std::move(value);
            }
        }
    } catch (...) {
        return 0;
    }
    return bytes;
}

size_t HttpConn::on_body(char* data, size_t size, size_t count, void* self)
{
    auto& http = *static_cast<HttpConn*>(self);
    const size_t bytes = size * count;
    if (!bytes) return 0;
    if (http.closing_.load(std::memory_order_acquire)) return 0;
    try {
        // One libcurl delivery is buffered, not the response. Further deliveries are paused until read().
        http.chunks_.emplace_back(data, bytes);
    } catch (...) {
        return 0;
    }
    if (http.curl_ && curl_easy_pause(http.curl_, CURLPAUSE_RECV) == CURLE_OK) http.paused_ = true;
    return bytes;
}

bool HttpConn::finished(CURLcode& result)
{
    int left = 0;
    while (CURLMsg* message = curl_multi_info_read(multi_, &left)) {
        if (message->msg != CURLMSG_DONE || message->easy_handle != curl_) continue;
        done_ = true;
        result_ = message->data.result;
        paused_ = false;
    }
    result = result_;
    return done_;
}

uint32_t HttpConn::open(const std::wstring& url, LogFn log)
{
    std::lock_guard<std::mutex> lock(io_);
    closing_.store(false, std::memory_order_release);
    reset();
    log_ = log;
    initialize_curl();
    std::string address;
    try { address = narrow(url); } catch (const std::range_error&) { return 0; }
    if (address.empty()) return 0;

    multi_ = curl_multi_init();
    curl_ = curl_easy_init();
    if (!multi_ || !curl_) { reset(); return 0; }
    char error[CURL_ERROR_SIZE] = {};
    curl_easy_setopt(curl_, CURLOPT_ERRORBUFFER, error);
    curl_easy_setopt(curl_, CURLOPT_URL, address.c_str());
    curl_easy_setopt(curl_, CURLOPT_USERAGENT, "GTA6-Custom-Radio/1.0 (Linux)");
    curl_easy_setopt(curl_, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl_, CURLOPT_CONNECTTIMEOUT_MS, 8000L);
    curl_easy_setopt(curl_, CURLOPT_LOW_SPEED_LIMIT, 1L);
    curl_easy_setopt(curl_, CURLOPT_LOW_SPEED_TIME, 10L);
    curl_easy_setopt(curl_, CURLOPT_TCP_KEEPALIVE, 1L);
    curl_easy_setopt(curl_, CURLOPT_PROTOCOLS_STR, "http,https");
    curl_easy_setopt(curl_, CURLOPT_REDIR_PROTOCOLS_STR, "http,https");
    curl_easy_setopt(curl_, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl_, CURLOPT_MAXREDIRS, 5L);
    curl_easy_setopt(curl_, CURLOPT_SSL_VERIFYPEER, 1L);
    curl_easy_setopt(curl_, CURLOPT_SSL_VERIFYHOST, 2L);
    curl_easy_setopt(curl_, CURLOPT_HEADERDATA, this);
    curl_easy_setopt(curl_, CURLOPT_HEADERFUNCTION, &HttpConn::on_header);
    curl_easy_setopt(curl_, CURLOPT_WRITEDATA, this);
    curl_easy_setopt(curl_, CURLOPT_WRITEFUNCTION, &HttpConn::on_body);
    request_headers_ = curl_slist_append(nullptr, "Icy-MetaData:1");
    if (!request_headers_) { reset(); return 0; }
    curl_easy_setopt(curl_, CURLOPT_HTTPHEADER, request_headers_);
    const CURLMcode added = curl_multi_add_handle(multi_, curl_);
    if (added != CURLM_OK) {
        reset();
        return 0;
    }

    uint32_t answer = 0;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    int running = 0;
    for (;;) {
        if (closing_.load(std::memory_order_acquire)) break;
        const CURLMcode performed = curl_multi_perform(multi_, &running);
        if (performed != CURLM_OK) break;
        long status = 0;
        if (headers_done_ && curl_easy_getinfo(curl_, CURLINFO_RESPONSE_CODE, &status) == CURLE_OK && status > 0) {
            status_ = static_cast<uint32_t>(status);
            answer = status_;
            break;
        }
        CURLcode result = CURLE_OK;
        if (finished(result)) break;
        if (std::chrono::steady_clock::now() >= deadline) break;
        int descriptors = 0;
        const CURLMcode waited = curl_multi_poll(multi_, nullptr, 0, 100, &descriptors);
        if (waited != CURLM_OK) break;
    }
    // libcurl retains these option pointers for the lifetime of the streaming transfer.
    curl_easy_setopt(curl_, CURLOPT_ERRORBUFFER, nullptr);
    if (!answer) {
        if (log_ && !closing_.load(std::memory_order_acquire))
            log_("custom-radio: connect failed for '%s'%s%s", address.c_str(), error[0] ? ": " : "", error);
        reset();
    }
    return answer;
}

std::wstring HttpConn::header(const std::wstring& name)
{
    std::lock_guard<std::mutex> lock(io_);
    const auto it = headers_.find(lower(narrow(name)));
    return it == headers_.end() ? std::wstring() : header_text(it->second);
}

std::wstring HttpConn::content_type()
{
    std::lock_guard<std::mutex> lock(io_);
    const auto it = headers_.find("content-type");
    return it == headers_.end() ? std::wstring() : header_text(lower(it->second));
}

size_t HttpConn::read(void* dst, size_t n)
{
    if (!dst || !n) return 0;
    std::lock_guard<std::mutex> lock(io_);
    if (!curl_ || closing_.load(std::memory_order_acquire)) return 0;
    while (chunks_.empty()) {
        if (done_ || closing_.load(std::memory_order_acquire)) return 0;
        if (paused_) {
            if (curl_easy_pause(curl_, CURLPAUSE_CONT) != CURLE_OK) return 0;
            paused_ = false;
        }
        int running = 0;
        if (curl_multi_perform(multi_, &running) != CURLM_OK) return 0;
        if (!chunks_.empty()) break;
        CURLcode result = CURLE_OK;
        if (finished(result)) return 0;
        int descriptors = 0;
        if (curl_multi_poll(multi_, nullptr, 0, 100, &descriptors) != CURLM_OK) return 0;
    }
    if (chunks_.empty()) return 0;
    std::string& first = chunks_.front();
    const size_t available = first.size() - offset_;
    const size_t take = std::min(n, available);
    std::memcpy(dst, first.data() + offset_, take);
    offset_ += take;
    if (offset_ == first.size()) {
        chunks_.pop_front();
        offset_ = 0;
    }
    return take;
}

} // namespace fm::platform
