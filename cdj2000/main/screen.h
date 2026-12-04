// The deck's screen, from the main board's side: what the display processor
// is sent over the link (common/screen_link.h, docs/screen.md).
#pragma once

namespace screen {
void flip_due();        // a frame drawn ahead, switched to if its panel frame has come (XDJ; cheap: call while idle)
void service();         // call every pass: a state ~30 times a second, a track's title and peaks as they come
void summary(char *line, int len);   // the frame's cost by part, for the console
} // namespace screen
