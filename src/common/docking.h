#pragma once

#include <string>
#include <vector>

// Winamp-style window docking: windows snap to screen edges and to each other, and windows docked
// to the main window (directly or through each other) move with it.
namespace wsz::docking {

void add(HWND wnd);
void remove(HWND wnd);

// Wasabi's snap points (modern skins): a dragged window snaps (within 10 px, per axis) so that its
// point meets another window's point of the same id, and windows whose same-id points coincide move
// together like touching ones. x/y from the left/top edge, or from the right/bottom one.
struct SnapPoint {
    std::string id;
    int x = 0, y = 0;
    bool from_left = true, from_top = true;
};
void set_snap_points(HWND wnd, std::vector<SnapPoint> points);

// Wasabi's snapadjust (modern skins): how far in from each edge the window's snapping and docking edges
// lie (`inset.right` from the right edge, ...).
void set_snap_adjust(HWND wnd, const RECT& inset);

// WM_WINDOWPOSCHANGING: snaps a move to the work area and to the other visible windows.
void snap(HWND wnd, WINDOWPOS* wp);

// Windows docked to `leader`, transitively through visible ones; hidden windows touching them are
// included too (leader excluded).
std::vector<HWND> docked_to(HWND leader);

// Main window drag: WM_ENTERSIZEMOVE -> begin, WM_MOVE -> moved, WM_EXITSIZEMOVE -> end.
void begin_group_move(HWND leader);
void group_moved(HWND leader);
void end_group_move();

// Window drag done by hand (windows are all client area, like Winamp; no system move loop).
// begin_move captures the mouse; with `group`, windows docked to `wnd` follow it.
void begin_move(HWND wnd, bool group);
bool moving(HWND wnd);
// `wnd` follows a window being moved (docked to it).
bool following(HWND wnd);
void move_to_cursor(HWND wnd);
// Returns true if `wnd` was being moved.
bool end_move(HWND wnd);

// Resize drag: moves the dragged edges of `r` (the proposed window rect) onto nearby work-area and
// window edges. Same settings as snap() (docking on, distance, Shift inverts).
struct Edges { bool left, top, right, bottom; };
void snap_resize(HWND wnd, RECT& r, Edges edges);

// Size change of a window (shade/double size/resize): docked windows below its old bottom edge
// shift by the height delta, those right of its old right edge by the width delta.
void resized(HWND wnd, const RECT& before, const RECT& after, const std::vector<HWND>& docked_before);

// Several windows resized at once (double size for all windows): begin records how the windows docked
// to `root` attach to each other and suspends resized(); end puts each one back against the window it
// was attached to, at the same side and offset, using the new sizes; offset_scale scales the offsets (a
// modern skin's scale changing every window by the same factor).
void begin_relayout(HWND root);
// Wasabi's WindowTracker::beforeRedock / afterRedock (a modern skin's Layout.beforeRedock / redock around a change
// of its snap edges): before_redock gives the window's snap-adjusted rect; after_redock finds the visible windows
// docked to that old rect (on each side, then on along the same axis) and shifts them by how far that edge moved.
// Returns the windows moved.
RECT before_redock(HWND wnd);
// now: the window's snap-adjusted rect to compare with (default: its current one), for a window not placed yet.
std::vector<HWND> after_redock(HWND wnd, const RECT& original, const RECT* now = nullptr);
void end_relayout(double offset_scale = 1.0);
bool relayout_active();

} // namespace wsz::docking
