#include "samsung_tv.h"
#include "util.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#include <curl/curl.h>

#include <chrono>
#include <set>
#include <thread>
#include <utility>

namespace samsung_tv {
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;

bool valid_address(const std::string& address) {
    in_addr ip{};
    if (inet_pton(AF_INET, address.c_str(), &ip) != 1) return false;
    const auto value = ntohl(ip.s_addr);
    return value >> 24 == 10 || value >> 20 == 0xac1 || value >> 16 == 0xc0a8 ||
           value >> 16 == 0xa9fe;
}

std::vector<std::string> discover() {
    const int fd = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (fd < 0) return {};
    sockaddr_in multicast{};
#ifdef PLATFORM_PS5
    multicast.sin_len = sizeof(multicast);
#endif
    multicast.sin_family = AF_INET;
    multicast.sin_port = htons(1900);
    inet_pton(AF_INET, "239.255.255.250", &multicast.sin_addr);
    for (const char* target : {"urn:samsung.com:device:RemoteControlReceiver:1", "ssdp:all"}) {
        const std::string request = std::string("M-SEARCH * HTTP/1.1\r\nHOST: 239.255.255.250:1900\r\n"
            "MAN: \"ssdp:discover\"\r\nMX: 2\r\nST: ") + target + "\r\n\r\n";
        sendto(fd, request.data(), request.size(), 0,
               reinterpret_cast<const sockaddr*>(&multicast), sizeof(multicast));
    }
    std::set<std::string> devices;
    const auto deadline = Clock::now() + 3s;
    while (Clock::now() < deadline && devices.size() < 16) {
        pollfd ready{fd, POLLIN, 0};
        if (poll(&ready, 1, 100) <= 0 || !(ready.revents & POLLIN)) continue;
        sockaddr_in peer{};
        socklen_t length = sizeof(peer);
        char buffer[4096];
        const auto count = recvfrom(fd, buffer, sizeof(buffer), MSG_DONTWAIT,
                                    reinterpret_cast<sockaddr*>(&peer), &length);
        if (count <= 0) continue;
        const auto reply = lower(std::string(buffer, size_t(count)));
        if (reply.find("samsung") == std::string::npos && reply.find("tizen") == std::string::npos)
            continue;
        char address[INET_ADDRSTRLEN];
        if (inet_ntop(AF_INET, &peer.sin_addr, address, sizeof(address)) && valid_address(address))
            devices.emplace(address);
    }
    close(fd);
    return {devices.begin(), devices.end()};
}

Remote::Remote(std::string address, std::string token)
    : address_(std::move(address)), token_(std::move(token)) {}
Remote::~Remote() { disconnect(); }

void Remote::disconnect() {
    if (socket_) curl_easy_cleanup(socket_);
    socket_ = nullptr;
}

bool Remote::connect(bool pairing) {
    if (socket_) return true;
    if (!valid_address(address_) || token_.find_first_not_of("0123456789") != std::string::npos)
        return false;
    auto* curl = curl_easy_init();
    if (!curl) return false;
    // The TV uses a self-signed certificate. This exception is scoped to
    // the selected LAN IP and the Samsung remote-control endpoint.
    const auto url = "wss://" + address_ +
        ":8002/api/v2/channels/samsung.remote.control?name=U3RyZW1pbyBQbHVz" +
        (token_.empty() ? "" : "&token=" + token_);
    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 0L);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 0L);
    curl_easy_setopt(curl, CURLOPT_PROXY, "");
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT_MS, 2500L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT_MS, 4000L);
    curl_easy_setopt(curl, CURLOPT_CONNECT_ONLY, 2L);
    if (curl_easy_perform(curl) == CURLE_OK) {
        const auto deadline = Clock::now() + (pairing ? 35s : 3s);
        std::string payload;
        while (Clock::now() < deadline) {
            char chunk[2048];
            size_t size = 0;
            const curl_ws_frame* frame = nullptr;
            const auto result = curl_ws_recv(curl, chunk, sizeof(chunk), &size, &frame);
            if (result == CURLE_AGAIN) {
                std::this_thread::sleep_for(20ms);
                continue;
            }
            if (result != CURLE_OK || !frame || (frame->flags & CURLWS_CLOSE)) break;
            if (!(frame->flags & (CURLWS_TEXT | CURLWS_CONT))) continue;
            if (payload.size() + size > 16384) break;
            payload.append(chunk, size);
            if (frame->bytesleft || (frame->flags & CURLWS_CONT)) continue;
            const auto message = json::parse(payload, nullptr, false);
            payload.clear();
            const auto event = jstr(message, "event");
            if (event == "ms.channel.unauthorized" || event == "ms.channel.timeOut") break;
            if (event == "ms.channel.connect") {
                if (message.contains("data")) {
                    auto token = jstr(message["data"], "token");
                    if (!token.empty() && token.size() <= 64 &&
                        token.find_first_not_of("0123456789") == std::string::npos)
                        token_ = std::move(token);
                }
                socket_ = curl;
                last_activity_ = Clock::now();
                return true;
            }
        }
    }
    curl_easy_cleanup(curl);
    return false;
}

bool Remote::send(Key key) {
    const char* code = key == Key::Up ? "KEY_VOLUP" : key == Key::Down ? "KEY_VOLDOWN" : "KEY_MUTE";
    const std::string message = std::string(R"({"method":"ms.remote.control","params":{"Cmd":"Click","DataOfCmd":")") +
        code + R"(","Option":"false","TypeOfRemote":"SendRemoteKey"}})";
    if (socket_ && Clock::now() - last_activity_ >= 15s) disconnect();
    // A TV may close the session between key presses. Observe queued close
    // frames before attempting a new command on the cached connection.
    for (int i = 0; socket_ && i < 8; ++i) {
        char buffer[1024];
        size_t received = 0;
        const curl_ws_frame* frame = nullptr;
        const auto result = curl_ws_recv(socket_, buffer, sizeof(buffer), &received, &frame);
        if (result == CURLE_AGAIN) break;
        if (result != CURLE_OK || !frame || (frame->flags & CURLWS_CLOSE)) disconnect();
    }
    for (int attempt = 0; attempt < 2; ++attempt) {
        if (!connect(false)) continue;
        size_t sent = 0;
        const auto result = curl_ws_send(socket_, message.data(), message.size(), &sent, 0, CURLWS_TEXT);
        if (result == CURLE_OK && sent == message.size()) {
            last_activity_ = Clock::now();
            return true;
        }
        disconnect();
        // Avoid replaying a command after a partial send, especially mute.
        if (sent) break;
    }
    return false;
}
}
