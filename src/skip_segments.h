#pragma once

#include <vector>

#include "player.h"

// Intro / outro detection from container chapter titles.
enum class SkipKind { Intro, Outro };

struct SkipSegment {
	SkipKind kind = SkipKind::Intro;
	double start = 0;
	double end = 0;
};

// Classifies chapters by (case-insensitive) title. Segments shorter than 5 s
// or longer than 10 min are ignored as bogus. `duration` (0 = unknown) clamps
// the end of a segment.
std::vector<SkipSegment> detect_skip_segments(const std::vector<Player::Chapter>& chapters, double duration);

// The segment `pos` falls in, with at least one second left to skip over;
// nullptr when none.
const SkipSegment* active_skip_segment(const std::vector<SkipSegment>& segs, double pos);
