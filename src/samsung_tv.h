#pragma once

#include <chrono>
#include <string>
#include <vector>

namespace samsung_tv {
enum class Key { Up, Down, Mute };
std::vector<std::string> discover();
bool valid_address(const std::string& address);

// The caller serializes access on a background worker.
class Remote {
public:
    Remote(std::string address, std::string token);
    ~Remote();
    Remote(const Remote&) = delete;
    Remote& operator=(const Remote&) = delete;

    bool connect(bool pairing);
    bool send(Key key);
    const std::string& token() const { return token_; }

private:
    void disconnect();
    std::string address_, token_;
    void* socket_ = nullptr;
    std::chrono::steady_clock::time_point last_activity_{};
};
}
