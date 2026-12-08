#include "skip_segments.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <string>

namespace {

constexpr double kMinSegment = 5.0;
constexpr double kMaxSegment = 600.0;

std::string normalize(const std::string& s) {
	std::string out;
	for (unsigned char c : s) out += static_cast<char>(std::tolower(c));
	const auto first = out.find_first_not_of(" \t\r\n");
	if (first == std::string::npos) return {};
	const auto last = out.find_last_not_of(" \t\r\n");
	return out.substr(first, last - first + 1);
}

bool word_char(char c) { return std::isalnum(static_cast<unsigned char>(c)) != 0; }

// The title starts with `key` followed by a non-alphanumeric boundary or end.
bool has_prefix_word(const std::string& title, const std::string& key) {
	if (title.compare(0, key.size(), key) != 0) return false;
	return title.size() == key.size() || !word_char(title[key.size()]);
}

bool matches(const std::string& title, const char* const* keys, size_t count) {
	for (size_t i = 0; i < count; ++i) {
		const std::string key = keys[i];
		if (has_prefix_word(title, key)) return true;
		// Longer words are distinctive enough to match anywhere ("Closing Credits").
		if (key.size() >= 6 && title.find(key) != std::string::npos) return true;
	}
	return false;
}

const char* const kIntro[] = {"intro", "opening", "op", "recap", "previously on", "title sequence"};
const char* const kOutro[] = {"outro", "ending", "ed", "credits", "end credits", "preview", "next episode"};

}  // namespace

std::vector<SkipSegment> detect_skip_segments(const std::vector<Player::Chapter>& chapters, double duration) {
	std::vector<SkipSegment> out;
	for (const auto& ch : chapters) {
		if (!std::isfinite(ch.start) || !std::isfinite(ch.end)) continue;
		const std::string title = normalize(ch.title);
		if (title.empty()) continue;
		SkipKind kind;
		if (matches(title, kIntro, std::size(kIntro))) kind = SkipKind::Intro;
		else if (matches(title, kOutro, std::size(kOutro))) kind = SkipKind::Outro;
		else continue;
		double start = std::max(0.0, ch.start);
		double end = ch.end;
		if (duration > 0) end = std::min(end, duration);
		const double length = end - start;
		if (length < kMinSegment || length > kMaxSegment) continue;
		out.push_back({kind, start, end});
	}
	return out;
}

const SkipSegment* active_skip_segment(const std::vector<SkipSegment>& segs, double pos) {
	for (const auto& seg : segs)
		if (pos >= seg.start && pos < seg.end - 1.0) return &seg;
	return nullptr;
}
