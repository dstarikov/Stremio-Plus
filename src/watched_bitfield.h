#pragma once
// Stremio's library `state.watched` codec:
//   <anchorVideoId>:<anchorLength>:<base64(zlib(bitfield bytes))>
// Bit i (LSB first inside each byte) is the watched flag of the i-th video in
// the series' canonical episode order. Video ids may contain ':' themselves,
// so the string is split from the right.
#include <set>
#include <string>
#include <vector>

namespace watched_bitfield {

std::string base64_encode(const std::vector<unsigned char>& data);
bool base64_decode(const std::string& text, std::vector<unsigned char>& out);

// Returns the watched ids among `videos`. Empty/malformed input yields an empty set.
std::set<std::string> decode(const std::string& watched, const std::vector<std::string>& videos);

// Encodes `videos` (canonical order) with `watched` flags. The anchor is
// `last_video_id`; when it is not part
// of `videos` the last video is used. Returns "" when `videos` is empty.
std::string encode(const std::vector<std::string>& videos, const std::set<std::string>& watched,
                   const std::string& last_video_id);

} // namespace watched_bitfield
