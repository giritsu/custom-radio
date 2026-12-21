#include "../src/platform/http.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <functional>
#include <iostream>
#include <map>
#include <string>
#include <thread>

namespace {
int failures = 0;
#define CHECK(value) do { if (!(value)) { std::cerr << "FAIL line " << __LINE__ << ": " #value "\n"; ++failures; } } while (0)
void log_line(const char*, ...) {}

class Server {
public:
    using Handler = std::function<void(int, const std::string&)>;
    explicit Server(Handler handler) : handler_(std::move(handler))
    {
        listener_ = socket(AF_INET, SOCK_STREAM, 0);
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        if (listener_ < 0 || bind(listener_, reinterpret_cast<sockaddr*>(&address), sizeof address) != 0 ||
            listen(listener_, 8) != 0) std::abort();
        socklen_t size = sizeof address;
        getsockname(listener_, reinterpret_cast<sockaddr*>(&address), &size);
        port_ = ntohs(address.sin_port);
        thread_ = std::thread([this] { run(); });
    }
    ~Server()
    {
        quit_ = true;
        shutdown(listener_, SHUT_RDWR);
        thread_.join();
        close(listener_);
    }
    std::string url(const std::string& path) const { return "http://127.0.0.1:" + std::to_string(port_) + path; }

private:
    void run()
    {
        while (!quit_) {
            pollfd waiting{listener_, POLLIN, 0};
            if (poll(&waiting, 1, 20) <= 0 || !(waiting.revents & POLLIN)) continue;
            const int client = accept(listener_, nullptr, nullptr);
            if (client < 0) continue;
            std::string request;
            char buffer[4096];
            while (request.find("\r\n\r\n") == std::string::npos) {
                const ssize_t got = recv(client, buffer, sizeof buffer, 0);
                if (got <= 0) break;
                request.append(buffer, static_cast<size_t>(got));
            }
            handler_(client, request);
            close(client);
        }
    }
    int listener_ = -1, port_ = 0;
    std::atomic<bool> quit_{false};
    Handler handler_;
    std::thread thread_;
};

void send_all(int socket, const std::string& bytes)
{
    size_t at = 0;
    while (at < bytes.size()) {
        const ssize_t n = send(socket, bytes.data() + at, bytes.size() - at, MSG_NOSIGNAL);
        if (n > 0) { at += static_cast<size_t>(n); continue; }
        if (n < 0 && errno == EINTR) continue;
        return;
    }
}

void streaming()
{
    std::atomic<int> calls{0};
    Server server([&](int client, const std::string& request) {
        const int call = ++calls;
        CHECK(request.find("Icy-MetaData:1") != std::string::npos);
        if (call == 1) {
            send_all(client, "HTTP/1.1 200 OK\r\nContent-Type: Audio/MPEG; Charset=Binary\r\nicy-metaint:16\r\nicy-name: Loopback Caf\xC3\xA9\r\n\r\nabc");
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            send_all(client, "defgh");
        } else if (call == 2) {
            send_all(client, "HTTP/1.1 206 Partial Content\r\nContent-Type: AUDIO/OGG\r\nTransfer-Encoding: chunked\r\n\r\n"
                             "3\r\nxyz\r\n4\r\n1234\r\n0\r\n\r\n");
        } else if (call == 3) {
            send_all(client, "HTTP/1.1 404 Not Found\r\nContent-Type: text/plain\r\nContent-Length: 4\r\n\r\nnope");
        } else {
            send_all(client, "HTTP/1.1 200 OK\r\nContent-Type: audio/mpeg\r\n\r\n");
            std::this_thread::sleep_for(std::chrono::seconds(2));
        }
    });
    fm::platform::HttpConn http;
    CHECK(http.open(fm::platform::widen(server.url("/stream")), &log_line) == 200);
    CHECK(http.content_type() == L"audio/mpeg; charset=binary");
    CHECK(http.header(L"ICY-NAME") == L"Loopback Caf\u00e9");
    CHECK(http.header(L"IcY-MeTaInT") == L"16");
    char out[16] = {};
    CHECK(http.read(out, 3) == 3 && std::string(out, 3) == "abc");
    CHECK(http.read(out, sizeof out) == 5 && std::string(out, 5) == "defgh");
    CHECK(http.read(out, sizeof out) == 0);
    http.close();

    CHECK(http.open(fm::platform::widen(server.url("/chunked")), &log_line) == 206);
    std::string decoded;
    for (size_t n; (n = http.read(out, 2)) != 0;) decoded.append(out, n);
    CHECK(decoded == "xyz1234");
    http.close();
    CHECK(http.open(fm::platform::widen(server.url("/missing")), &log_line) == 404);
    http.close();

    CHECK(http.open(fm::platform::widen(server.url("/wait")), &log_line) == 200);
    std::thread cancel([&] {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        http.close();
    });
    const auto started = std::chrono::steady_clock::now();
    CHECK(http.read(out, sizeof out) == 0);
    cancel.join();
    CHECK(std::chrono::steady_clock::now() - started < std::chrono::milliseconds(600));
    CHECK(http.open(L"file:///etc/passwd", &log_line) == 0);
}
} // namespace

int main()
{
    streaming();
    std::cout << (failures ? "HTTP stream: FAIL\n" : "HTTP stream: PASS\n");
    return failures ? 1 : 0;
}
