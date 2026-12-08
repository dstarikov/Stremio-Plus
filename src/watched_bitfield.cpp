#include "watched_bitfield.h"

#include <zlib.h>

#include <cstdint>
#include <cstdlib>

namespace watched_bitfield {

static const char kAlphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

std::string base64_encode(const std::vector<unsigned char>& data) {
	std::string out;
	out.reserve((data.size() + 2) / 3 * 4);
	size_t i = 0;
	for (; i + 2 < data.size(); i += 3) {
		const uint32_t v = (uint32_t(data[i]) << 16) | (uint32_t(data[i + 1]) << 8) | data[i + 2];
		out += kAlphabet[v >> 18]; out += kAlphabet[(v >> 12) & 63];
		out += kAlphabet[(v >> 6) & 63]; out += kAlphabet[v & 63];
	}
	if (i + 1 == data.size()) {
		const uint32_t v = uint32_t(data[i]) << 16;
		out += kAlphabet[v >> 18]; out += kAlphabet[(v >> 12) & 63]; out += "==";
	} else if (i + 2 == data.size()) {
		const uint32_t v = (uint32_t(data[i]) << 16) | (uint32_t(data[i + 1]) << 8);
		out += kAlphabet[v >> 18]; out += kAlphabet[(v >> 12) & 63]; out += kAlphabet[(v >> 6) & 63]; out += '=';
	}
	return out;
}

bool base64_decode(const std::string& text, std::vector<unsigned char>& out) {
	out.clear();
	uint32_t acc = 0;
	int bits = 0;
	size_t pad = 0;
	for (const char c : text) {
		int v;
		if (c >= 'A' && c <= 'Z') v = c - 'A';
		else if (c >= 'a' && c <= 'z') v = c - 'a' + 26;
		else if (c >= '0' && c <= '9') v = c - '0' + 52;
		else if (c == '+' || c == '-') v = 62;
		else if (c == '/' || c == '_') v = 63;
		else if (c == '=') { ++pad; continue; }
		else if (c == '\n' || c == '\r' || c == ' ') continue;
		else { out.clear(); return false; }
		if (pad) { out.clear(); return false; }  // data after padding
		acc = (acc << 6) | uint32_t(v);
		bits += 6;
		if (bits >= 8) { bits -= 8; out.push_back(static_cast<unsigned char>((acc >> bits) & 0xff)); }
	}
	return true;
}

static bool parse_size(const std::string& text, size_t& value) {
	if (text.empty() || text.size() > 9) return false;
	size_t v = 0;
	for (const char c : text) {
		if (c < '0' || c > '9') return false;
		v = v * 10 + size_t(c - '0');
	}
	value = v;
	return true;
}

std::set<std::string> decode(const std::string& watched, const std::vector<std::string>& videos) {
	std::set<std::string> result;
	if (watched.empty() || videos.empty()) return result;
	const size_t last = watched.rfind(':');
	if (last == std::string::npos || last == 0) return result;
	const size_t mid = watched.rfind(':', last - 1);
	if (mid == std::string::npos) return result;
	const std::string anchor = watched.substr(0, mid);
	size_t anchor_length = 0;
	if (!parse_size(watched.substr(mid + 1, last - mid - 1), anchor_length)) return result;
	std::vector<unsigned char> compressed;
	if (!base64_decode(watched.substr(last + 1), compressed) || compressed.empty()) return result;

	// Stored bitfields are tiny (one bit per episode); cap inflation to stay safe.
	std::vector<unsigned char> bytes;
	z_stream stream{};
	if (inflateInit(&stream) != Z_OK) return result;
	stream.next_in = compressed.data();
	stream.avail_in = static_cast<uInt>(compressed.size());
	unsigned char chunk[1024];
	int status = Z_OK;
	while (status == Z_OK && bytes.size() < (1u << 20)) {
		stream.next_out = chunk;
		stream.avail_out = sizeof(chunk);
		status = inflate(&stream, Z_NO_FLUSH);
		if (status != Z_OK && status != Z_STREAM_END) { inflateEnd(&stream); return result; }
		bytes.insert(bytes.end(), chunk, chunk + (sizeof(chunk) - stream.avail_out));
	}
	inflateEnd(&stream);
	if (status != Z_STREAM_END || bytes.size() > (1u << 20)) return result;

	// If episodes were inserted before the anchor since the string was written,
	// the stored bits are shifted relative to the current list.
	long offset = 0;
	for (size_t i = 0; i < videos.size(); ++i)
		if (videos[i] == anchor) { offset = long(anchor_length) - long(i + 1); break; }
	for (size_t i = 0; i < videos.size(); ++i) {
		const long bit = long(i) + offset;
		if (bit < 0 || size_t(bit) / 8 >= bytes.size()) continue;
		if ((bytes[size_t(bit) / 8] >> (bit % 8)) & 1) result.insert(videos[i]);
	}
	return result;
}

std::string encode(const std::vector<std::string>& videos, const std::set<std::string>& watched,
                   const std::string& last_video_id) {
	if (videos.empty()) return "";
	std::vector<unsigned char> bytes((videos.size() + 7) / 8, 0);
	for (size_t i = 0; i < videos.size(); ++i)
		if (watched.count(videos[i])) bytes[i / 8] |= static_cast<unsigned char>(1u << (i % 8));
	size_t anchor_index = videos.size() - 1;
	for (size_t i = 0; i < videos.size(); ++i)
		if (videos[i] == last_video_id) { anchor_index = i; break; }

	uLongf size = compressBound(static_cast<uLong>(bytes.size()));
	std::vector<unsigned char> compressed(size);
	if (compress2(compressed.data(), &size, bytes.data(), static_cast<uLong>(bytes.size()), Z_DEFAULT_COMPRESSION) != Z_OK)
		return "";
	compressed.resize(size);
	return videos[anchor_index] + ":" + std::to_string(anchor_index + 1) + ":" + base64_encode(compressed);
}

} // namespace watched_bitfield
