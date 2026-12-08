#include <cassert>
#include <cstdio>
#include <vector>

#include "skip_segments.h"

namespace {

Player::Chapter ch(double start, double end, const char* title) {
	Player::Chapter c;
	c.start = start;
	c.end = end;
	c.title = title;
	return c;
}

}  // namespace

int main() {
	// 1. Standard English & anime chapter titles.
	const std::vector<Player::Chapter> chapters = {
	    ch(0, 45, "Previously On"),
	    ch(45, 135, "OP"),
	    ch(135, 1250, "Part A"),
	    ch(1250, 1340, "ED 1"),
	    ch(1340, 1365, "Next Episode Preview"),
	};
	const auto segs = detect_skip_segments(chapters, 1365);
	assert(segs.size() == 4);
	assert(segs[0].kind == SkipKind::Intro && segs[0].start == 0 && segs[0].end == 45);
	assert(segs[1].kind == SkipKind::Intro && segs[1].start == 45 && segs[1].end == 135);
	assert(segs[2].kind == SkipKind::Outro && segs[2].start == 1250 && segs[2].end == 1340);
	assert(segs[3].kind == SkipKind::Outro && segs[3].start == 1340 && segs[3].end == 1365);

	// 2. Case-insensitive and word-boundary checks (do not match "Episode" as "ED" or "Open" as "OP").
	const std::vector<Player::Chapter> boundary = {
	    ch(0, 90, "Opening"),
	    ch(90, 180, "Open Sesame"),
	    ch(180, 270, "Episode 1"),
	    ch(270, 360, "Title Sequence"),
	    ch(360, 450, "Closing Credits"),
	    ch(450, 540, "Recap"),
	    ch(540, 630, "Ending"),
	};
	const auto bsegs = detect_skip_segments(boundary, 700);
	assert(bsegs.size() == 5);
	assert(bsegs[0].kind == SkipKind::Intro && bsegs[0].start == 0);
	assert(bsegs[1].kind == SkipKind::Intro && bsegs[1].start == 270);
	assert(bsegs[2].kind == SkipKind::Outro && bsegs[2].start == 360);
	assert(bsegs[3].kind == SkipKind::Intro && bsegs[3].start == 450);
	assert(bsegs[4].kind == SkipKind::Outro && bsegs[4].start == 540);

	// 3. Sanity bounds: ignore <5s and >10min (600s), clamp to duration.
	const std::vector<Player::Chapter> bounds = {
	    ch(0, 4.9, "Intro"),
	    ch(10, 611, "Intro"),
	    ch(700, 800, "Outro"),
	};
	const auto clamped = detect_skip_segments(bounds, 750);
	assert(clamped.size() == 1);
	assert(clamped[0].kind == SkipKind::Outro && clamped[0].start == 700 && clamped[0].end == 750);

	// 4. Active segment lookup (stops 1s before end).
	assert(active_skip_segment(segs, -1.0) == nullptr);
	assert(active_skip_segment(segs, 0.0) == &segs[0]);
	assert(active_skip_segment(segs, 43.9) == &segs[0]);
	assert(active_skip_segment(segs, 44.0) == nullptr);
	assert(active_skip_segment(segs, 45.0) == &segs[1]);
	assert(active_skip_segment(segs, 500.0) == nullptr);
	assert(active_skip_segment(segs, 1250.0) == &segs[2]);

	std::puts("skip_segments: PASS");
	return 0;
}
