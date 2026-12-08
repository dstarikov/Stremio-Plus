// Stremio state.watched codec: round trips, zlib payload, malformed input, compatibility.
#include "watched_bitfield.h"
#include <zlib.h>
#include <iostream>
#include <stdexcept>

static int checks = 0;
static void expect(bool ok, const char* name) {
    ++checks;
    if (!ok) throw std::runtime_error(name);
}
using namespace watched_bitfield;

static std::vector<std::string> ids(size_t n, const std::string& prefix = "tt0903747:1:") {
    std::vector<std::string> out;
    for (size_t i = 1; i <= n; ++i) out.push_back(prefix + std::to_string(i));
    return out;
}

int main() {
    try {
        const auto documented_ids = ids(5, "tt2934286:1:");
        expect(decode("tt2934286:1:5:5:eJyTZwAAAEAAIA==", documented_ids) ==
                   std::set<std::string>(documented_ids.begin(), documented_ids.end()),
               "decodes the watched field example published by Stremio");
        // base64
        std::vector<unsigned char> raw;
        expect(base64_encode({'M', 'a', 'n'}) == "TWFu" && base64_encode({'M', 'a'}) == "TWE=" &&
               base64_encode({'M'}) == "TQ==" && base64_encode({}) == "", "base64 vectors");
        expect(base64_decode("TWE=", raw) && raw == std::vector<unsigned char>({'M', 'a'}), "base64 decode");
        expect(!base64_decode("T*E=", raw), "base64 rejects garbage");

        // round trips of several sizes, including byte boundaries
        for (size_t n : {1u, 7u, 8u, 9u, 16u, 17u, 100u, 500u}) {
            auto v = ids(n);
            std::set<std::string> w;
            for (size_t i = 0; i < n; i += 3) w.insert(v[i]);
            const std::string s = encode(v, w, v.back());
            expect(!s.empty() && decode(s, v) == w, "round trip");
        }
        auto v = ids(10);
        expect(decode(encode(v, {}, v.back()), v).empty(), "none watched");
        expect(decode(encode(v, std::set<std::string>(v.begin(), v.end()), v.back()), v).size() == 10, "all watched");

        // exact Stremio layout: anchor with ':' inside, 1-based position, zlib payload, LSB-first bits
        const std::string s = encode(v, {v[0], v[2], v[9]}, v.back());
        expect(s.rfind("tt0903747:1:10:", 0) == 0, "anchor id, position, separator");
        std::vector<unsigned char> compressed;
        expect(base64_decode(s.substr(s.rfind(':') + 1), compressed) && compressed.size() > 2 &&
               compressed[0] == 0x78, "zlib header");
        unsigned char bytes[8]; uLongf size = sizeof bytes;
        expect(uncompress(bytes, &size, compressed.data(), compressed.size()) == Z_OK && size == 2, "inflates to ceil(n/8)");
        expect(bytes[0] == 0x05 && bytes[1] == 0x02, "bit i lives in byte i/8, mask 1<<(i%8)");

        // decode a string produced by Stremio's layout (hand-built)
        {
            unsigned char in[2] = {0x03, 0x00};
            unsigned char out[32]; uLongf out_size = sizeof out;
            compress2(out, &out_size, in, 2, 6);
            std::string official = "tt0903747:1:10:" + base64_encode(std::vector<unsigned char>(out, out + out_size));
            auto w = decode(official, v);
            expect(w == std::set<std::string>({v[0], v[1]}), "decodes Stremio-style string");
        }

        // episodes inserted before the anchor shift stored bits
        {
            auto old_ids = ids(3);
            const std::string stored = encode(old_ids, {old_ids[0], old_ids[2]}, old_ids.back());
            std::vector<std::string> now = {"x:0", old_ids[0], old_ids[1], old_ids[2]};
            expect(decode(stored, now) == std::set<std::string>({old_ids[0], old_ids[2]}), "offset when list grows before anchor");
        }
        // anchor absent => positional decode; unknown anchor in encode => last video
        expect(encode(v, {}, "nope").rfind("tt0903747:1:10:", 0) == 0, "unknown anchor falls back to last");
        expect(encode(v, {}, v[3]).rfind("tt0903747:1:4:", 0) == 0, "custom anchor position");

        // malformed / empty input never crashes and decodes to nothing
        for (const char* bad : {"", ":", "::", ":::", "a:b:c", "a:1:", "a:1:!!!", "a:1:AAAA", "a:-1:eJwDAAAAAAE=",
                                "justtext", "tt1:1:99999999999:eJwDAAAAAAE=", "tt1:1:2:eJw", "tt1:1:2:eJwDAAAAAAE=Zg=="})
            expect(decode(bad, v).empty(), bad);
        expect(decode(s, {}).empty(), "no videos");
        expect(encode({}, {}, "").empty(), "no videos encode");
        std::cout << "PASS: " << checks << " watched_bitfield checks\n";
    } catch (const std::exception& e) {
        std::cerr << "FAIL after " << checks << " checks: " << e.what() << "\n";
        return 1;
    }
}
