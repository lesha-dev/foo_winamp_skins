#include "common/stdafx.h"
#include "common/docking.h"
#include "common/config.h"

#include <algorithm>
#include <cmath>

namespace wsz::docking {
namespace {

std::vector<HWND> g_windows;
HWND g_leader = nullptr;
RECT g_leader_rect = {};
std::vector<HWND> g_group;
bool g_suppress = false; // programmatic moves: no snapping
HWND g_move_wnd = nullptr; // window being dragged by hand

enum class Side { below, above, right, left };
struct Attachment { HWND wnd, parent; Side side; int offset; };
std::vector<Attachment> g_layout; // begin_relayout .. end_relayout
bool g_relayout = false;
POINT g_grab = {};         // cursor offset from its top-left corner
std::vector<std::pair<HWND, std::vector<SnapPoint>>> g_snap_points;
std::vector<std::pair<HWND, RECT>> g_snap_adjust;

RECT inset_of(HWND w) {
    for (const auto& [h, r] : g_snap_adjust)
        if (h == w) return r;
    return {};
}

// The window's snapping edges for its window rect `r` (Wasabi's snapAdjustWindowRect).
RECT adjust(HWND w, RECT r) {
    const RECT i = inset_of(w);
    r.left += i.left;
    r.top += i.top;
    r.right -= i.right;
    r.bottom -= i.bottom;
    return r;
}

RECT raw_rect(HWND w) { RECT rc{}; GetWindowRect(w, &rc); return rc; }

const std::vector<SnapPoint>* points_of(HWND w) {
    for (const auto& [h, p] : g_snap_points)
        if (h == w) return p.empty() ? nullptr : &p;
    return nullptr;
}

// A point of `p` on window rect `r`, placed by the master point's relat flags (as Wasabi does for
// both windows of a pair).
POINT point_at(const RECT& r, const SnapPoint& p, const SnapPoint& master) {
    return {r.left + (master.from_left ? p.x : (r.right - r.left) + p.x), r.top + (master.from_top ? p.y : (r.bottom - r.top) + p.y)};
}

// Two windows count as docked when a pair of same-id points coincide (Wasabi's SnapPoint::match
// without a rect): master = the window the group is built from. Wasabi requires both axes, but
// snapping aligns each axis on its own, so a window snapped on one axis only looked attached yet
// stayed behind (overlapping, its edges don't touch either). Ours: points aligned on one axis and the
// windows touching or overlapping count as docked too.
bool points_meet(HWND master, HWND slave) {
    const RECT mr = raw_rect(master), sr = raw_rect(slave);
    const auto* mp = points_of(master);
    const auto* sp = points_of(slave);
    if (!mp || !sp) return false;
    const bool joined = mr.left <= sr.right && sr.left <= mr.right && mr.top <= sr.bottom && sr.top <= mr.bottom;
    for (const auto& m : *mp)
        for (const auto& s : *sp)
            if (m.id == s.id) {
                const POINT a = point_at(mr, m, m), b = point_at(sr, s, m);
                if ((a.x == b.x && a.y == b.y) || (joined && (a.x == b.x || a.y == b.y))) return true;
            }
    return false;
}

// Snapping and docking use the adjusted edges; moves use raw_rect.
RECT rect_of(HWND w) { return adjust(w, raw_rect(w)); }

bool overlaps(LONG a0, LONG a1, LONG b0, LONG b1) { return a0 < b1 && b0 < a1; }

bool touching(const RECT& a, const RECT& b) {
    const bool vert = (a.right == b.left || a.left == b.right) && overlaps(a.top, a.bottom, b.top, b.bottom);
    const bool horz = (a.bottom == b.top || a.top == b.bottom) && overlaps(a.left, a.right, b.left, b.right);
    return vert || horz;
}

// Snaps one coordinate: moves `pos` (edge at pos, other edge at pos + size) so that one of its edges
// lands on `line` when close enough. Returns true if snapped.
bool snap_axis(int& pos, int size, int line, int& best, int snap_distance) {
    const int d1 = line - pos, d2 = line - (pos + size);
    const int d = std::abs(d1) <= std::abs(d2) ? d1 : d2;
    if (std::abs(d) < snap_distance && std::abs(d) < std::abs(best)) { best = d; return true; }
    return false;
}

} // namespace

void add(HWND wnd) {
    if (std::find(g_windows.begin(), g_windows.end(), wnd) == g_windows.end()) g_windows.push_back(wnd);
}

void set_snap_points(HWND wnd, std::vector<SnapPoint> points) {
    for (auto& [h, p] : g_snap_points)
        if (h == wnd) {
            p = std::move(points);
            return;
        }
    g_snap_points.emplace_back(wnd, std::move(points));
}

void set_snap_adjust(HWND wnd, const RECT& inset) {
    for (auto& [h, r] : g_snap_adjust)
        if (h == wnd) {
            r = inset;
            return;
        }
    g_snap_adjust.emplace_back(wnd, inset);
}

void remove(HWND wnd) {
    g_snap_points.erase(std::remove_if(g_snap_points.begin(), g_snap_points.end(), [&](const auto& e) { return e.first == wnd; }),
                        g_snap_points.end());
    g_snap_adjust.erase(std::remove_if(g_snap_adjust.begin(), g_snap_adjust.end(), [&](const auto& e) { return e.first == wnd; }),
                        g_snap_adjust.end());
    g_windows.erase(std::remove(g_windows.begin(), g_windows.end(), wnd), g_windows.end());
    g_group.erase(std::remove(g_group.begin(), g_group.end(), wnd), g_group.end());
    if (g_leader == wnd) end_group_move();
    if (g_move_wnd == wnd) g_move_wnd = nullptr;
}

void snap(HWND wnd, WINDOWPOS* wp) {
    if ((wp->flags & SWP_NOMOVE) || g_suppress) return;
    // Shift inverts the docking setting while dragging, like Winamp.
    const bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
    if (config::snap.get() == shift) return;
    const int snap_distance = std::clamp(static_cast<int>(config::snap_distance.get()), 1, 99);
    const bool leading = g_leader == wnd;
    if (g_leader && !leading && std::find(g_group.begin(), g_group.end(), wnd) != g_group.end()) return; // moved by its leader
    const RECT cur = raw_rect(wnd);
    const int w = (wp->flags & SWP_NOSIZE) ? cur.right - cur.left : wp->cx;
    const int h = (wp->flags & SWP_NOSIZE) ? cur.bottom - cur.top : wp->cy;
    const RECT proposed{wp->x, wp->y, wp->x + w, wp->y + h};

    // Moving rects (snapping edges) at the proposed position: the window itself plus, for a group move, its
    // docked windows.
    std::vector<RECT> moving = {adjust(wnd, proposed)};
    if (leading) {
        const int dx = wp->x - cur.left, dy = wp->y - cur.top;
        for (HWND g : g_group) {
            RECT r = rect_of(g);
            OffsetRect(&r, dx, dy);
            moving.push_back(r);
        }
    }

    // Snap points first (Wasabi's SnapPoint::match before edge docking): the dragged window's points
    // against same-id points of the other windows, within 10 px, each axis once; that axis then isn't
    // edge-snapped.
    bool point_x = false, point_y = false;
    if (const auto* mine = points_of(wnd)) {
        RECT z = proposed; // snap points are on the window rect
        for (HWND other : g_windows) {
            if (other == wnd || !IsWindowVisible(other) || IsIconic(other)) continue;
            if (leading && std::find(g_group.begin(), g_group.end(), other) != g_group.end()) continue;
            const auto* theirs = points_of(other);
            if (!theirs) continue;
            const RECT o = raw_rect(other);
            for (const auto& m : *mine)
                for (const auto& s : *theirs) {
                    if (m.id != s.id) continue;
                    const POINT a = point_at(z, m, m), b = point_at(o, s, m);
                    if (!point_x && a.x > b.x - 10 && a.x < b.x + 10) {
                        OffsetRect(&z, b.x - a.x, 0);
                        point_x = true;
                    }
                    if (!point_y && a.y > b.y - 10 && a.y < b.y + 10) {
                        OffsetRect(&z, 0, b.y - a.y);
                        point_y = true;
                    }
                }
        }
        if (point_x || point_y) {
            const int dx = z.left - proposed.left, dy = z.top - proposed.top;
            wp->x += dx;
            wp->y += dy;
            for (RECT& m : moving) OffsetRect(&m, dx, dy);
        }
    }

    int best_x = snap_distance, best_y = snap_distance;
    for (const RECT& m : moving) {
        int x = m.left, y = m.top;
        const int mw = m.right - m.left, mh = m.bottom - m.top;
        MONITORINFO mi = {};
        mi.cbSize = sizeof(mi);
        if (GetMonitorInfoW(MonitorFromRect(&m, MONITOR_DEFAULTTONEAREST), &mi)) {
            snap_axis(x, mw, mi.rcWork.left, best_x, snap_distance);
            snap_axis(x, mw, mi.rcWork.right, best_x, snap_distance);
            snap_axis(y, mh, mi.rcWork.top, best_y, snap_distance);
            snap_axis(y, mh, mi.rcWork.bottom, best_y, snap_distance);
        }
        for (HWND other : g_windows) {
            if (other == wnd || !IsWindowVisible(other) || IsIconic(other)) continue;
            if (leading && std::find(g_group.begin(), g_group.end(), other) != g_group.end()) continue;
            const RECT o = rect_of(other);
            // Only snap to windows that are near on the other axis.
            if (overlaps(m.top - snap_distance, m.bottom + snap_distance, o.top, o.bottom)) {
                snap_axis(x, mw, o.left, best_x, snap_distance);
                snap_axis(x, mw, o.right, best_x, snap_distance);
            }
            if (overlaps(m.left - snap_distance, m.right + snap_distance, o.left, o.right)) {
                snap_axis(y, mh, o.top, best_y, snap_distance);
                snap_axis(y, mh, o.bottom, best_y, snap_distance);
            }
        }
    }
    if (!point_x && std::abs(best_x) < snap_distance) wp->x += best_x;
    if (!point_y && std::abs(best_y) < snap_distance) wp->y += best_y;
}

namespace {
// snap_resize on the snapping edges `r`.
void snap_edges(HWND wnd, RECT& r, Edges edges) {
    const bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
    if (config::snap.get() == shift || g_suppress) return;
    const int snap_distance = std::clamp(static_cast<int>(config::snap_distance.get()), 1, 99);
    std::vector<int> xs, ys; // candidate lines
    MONITORINFO mi = {};
    mi.cbSize = sizeof(mi);
    if (GetMonitorInfoW(MonitorFromRect(&r, MONITOR_DEFAULTTONEAREST), &mi)) {
        xs.insert(xs.end(), { mi.rcWork.left, mi.rcWork.right });
        ys.insert(ys.end(), { mi.rcWork.top, mi.rcWork.bottom });
    }
    for (HWND other : g_windows) {
        if (other == wnd || !IsWindowVisible(other) || IsIconic(other)) continue;
        const RECT o = rect_of(other);
        if (overlaps(r.top - snap_distance, r.bottom + snap_distance, o.top, o.bottom)) xs.insert(xs.end(), { o.left, o.right });
        if (overlaps(r.left - snap_distance, r.right + snap_distance, o.left, o.right)) ys.insert(ys.end(), { o.top, o.bottom });
    }
    auto edge = [&](LONG& e, const std::vector<int>& lines) {
        int best = snap_distance;
        for (int l : lines)
            if (std::abs(l - e) < std::abs(best)) best = l - e;
        if (std::abs(best) < snap_distance) e += best;
    };
    if (edges.left) edge(r.left, xs);
    if (edges.right) edge(r.right, xs);
    if (edges.top) edge(r.top, ys);
    if (edges.bottom) edge(r.bottom, ys);
}
} // namespace

void snap_resize(HWND wnd, RECT& r, Edges edges) {
    const RECT before = adjust(wnd, r);
    RECT a = before;
    snap_edges(wnd, a, edges);
    r.left += a.left - before.left;
    r.top += a.top - before.top;
    r.right += a.right - before.right;
    r.bottom += a.bottom - before.bottom;
}

// Like Winamp, closed (hidden) windows touching the group move with it, so they reopen docked;
// only open windows extend the chain further.
std::vector<HWND> docked_to(HWND leader) {
    std::vector<HWND> group;
    std::vector<std::pair<HWND, RECT>> rects = { { leader, rect_of(leader) } };
    bool grew = true;
    while (grew) {
        grew = false;
        for (HWND w : g_windows) {
            if (w == leader || IsIconic(w)) continue;
            if (std::find(group.begin(), group.end(), w) != group.end()) continue;
            const RECT r = rect_of(w);
            for (auto& [gw, g] : rects) {
                // touching edges, or (Wasabi) same-id snap points that coincide
                if (touching(r, g) || points_meet(gw, w)) {
                    group.push_back(w);
                    if (IsWindowVisible(w)) { rects.emplace_back(w, r); grew = true; }
                    break;
                }
            }
        }
    }
    return group;
}

void begin_group_move(HWND leader) {
    g_leader = leader;
    g_leader_rect = raw_rect(leader);
    g_group = docked_to(leader);
}

void group_moved(HWND leader) {
    if (leader != g_leader || g_group.empty()) return;
    const RECT now = raw_rect(leader);
    const int dx = now.left - g_leader_rect.left, dy = now.top - g_leader_rect.top;
    g_leader_rect = now;
    if (!dx && !dy) return;
    HDWP dwp = BeginDeferWindowPos(static_cast<int>(g_group.size()));
    for (HWND w : g_group) {
        const RECT r = raw_rect(w);
        if (dwp) dwp = DeferWindowPos(dwp, w, nullptr, r.left + dx, r.top + dy, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    }
    if (dwp) EndDeferWindowPos(dwp);
}

void end_group_move() {
    g_leader = nullptr;
    g_group.clear();
}

void begin_move(HWND wnd, bool group) {
    POINT pt{};
    GetCursorPos(&pt);
    const RECT rc = raw_rect(wnd);
    g_move_wnd = wnd;
    g_grab = { pt.x - rc.left, pt.y - rc.top };
    if (group) begin_group_move(wnd);
    SetCapture(wnd);
}

bool moving(HWND wnd) { return wnd && g_move_wnd == wnd; }

bool following(HWND wnd) { return wnd && g_leader && std::find(g_group.begin(), g_group.end(), wnd) != g_group.end(); }

void move_to_cursor(HWND wnd) {
    if (!moving(wnd)) return;
    POINT pt{};
    GetCursorPos(&pt);
    SetWindowPos(wnd, nullptr, pt.x - g_grab.x, pt.y - g_grab.y, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    group_moved(wnd);
}

bool end_move(HWND wnd) {
    if (!moving(wnd)) return false;
    g_move_wnd = nullptr;
    if (g_leader == wnd) end_group_move();
    if (GetCapture() == wnd) ReleaseCapture();
    return true;
}

void begin_relayout(HWND root) {
    g_layout.clear();
    g_relayout = true;
    // Same walk as docked_to(), remembering which window each one was found against.
    std::vector<HWND> placed = { root };
    std::vector<HWND> chain = { root }; // visible ones extend it
    bool grew = true;
    while (grew) {
        grew = false;
        for (HWND w : g_windows) {
            if (IsIconic(w) || std::find(placed.begin(), placed.end(), w) != placed.end()) continue;
            const RECT r = rect_of(w);
            for (HWND p : chain) {
                const RECT pr = rect_of(p);
                if (!touching(r, pr)) continue;
                Attachment a{ w, p, Side::below, 0 };
                if (r.top == pr.bottom) a = { w, p, Side::below, r.left - pr.left };
                else if (r.bottom == pr.top) a = { w, p, Side::above, r.left - pr.left };
                else if (r.left == pr.right) a = { w, p, Side::right, r.top - pr.top };
                else a = { w, p, Side::left, r.top - pr.top };
                g_layout.push_back(a);
                placed.push_back(w);
                if (IsWindowVisible(w)) { chain.push_back(w); grew = true; }
                break;
            }
        }
    }
}

bool relayout_active() { return g_relayout; }

RECT before_redock(HWND wnd) { return rect_of(wnd); }

std::vector<HWND> after_redock(HWND wnd, const RECT& original, const RECT* now_rect) {
    if (!IsWindow(wnd) || std::find(g_windows.begin(), g_windows.end(), wnd) == g_windows.end()) return {};
    std::vector<HWND> sides[4]; // bottom, top, right, left
    auto has = [](const std::vector<HWND>& v, HWND w) { return std::find(v.begin(), v.end(), w) != v.end(); };
    // WindowTracker::recursAddToMoveWindows: axis -1 all sides, 1 bottom / top only, 0 right / left only
    auto collect = [&](auto&& self, HWND from, const RECT& r1, int axis) -> void {
        for (HWND w : g_windows) {
            if (w == from || !IsWindowVisible(w) || IsIconic(w)) continue;
            const RECT r2 = rect_of(w);
            if (axis != 0 && r2.top == r1.bottom && !has(sides[0], w) && r2.right >= r1.left && r2.left <= r1.right) {
                sides[0].push_back(w);
                self(self, w, r2, 1);
            }
            if (axis != 1 && r2.left == r1.right && !has(sides[2], w) && r2.bottom >= r1.top && r2.top <= r1.bottom) {
                sides[2].push_back(w);
                self(self, w, r2, 0);
            }
            if (axis != 1 && r2.right == r1.left && !has(sides[3], w) && r2.bottom >= r1.top && r2.top <= r1.bottom) {
                sides[3].push_back(w);
                self(self, w, r2, 0);
            }
            if (axis != 0 && r2.bottom == r1.top && !has(sides[1], w) && r2.right >= r1.left && r2.left <= r1.right) {
                sides[1].push_back(w);
                self(self, w, r2, 1);
            }
        }
    };
    collect(collect, wnd, original, -1);
    const RECT now = now_rect ? *now_rect : rect_of(wnd);
    const int dy[4] = {now.bottom - original.bottom, now.top - original.top, 0, 0};
    const int dx[4] = {0, 0, now.right - original.right, now.left - original.left};
    std::vector<HWND> moved;
    g_suppress = true;
    for (int s = 0; s < 4; ++s) {
        if (!dx[s] && !dy[s]) continue;
        for (HWND w : sides[s]) {
            if (w == wnd || !IsWindow(w)) continue;
            const RECT r = raw_rect(w);
            SetWindowPos(w, nullptr, r.left + dx[s], r.top + dy[s], 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
            if (!has(moved, w)) moved.push_back(w);
        }
    }
    g_suppress = false;
    return moved;
}

void end_relayout(double offset_scale) {
    g_relayout = false;
    g_suppress = true;
    for (const Attachment& a : g_layout) {
        if (!IsWindow(a.wnd) || !IsWindow(a.parent)) continue;
        const RECT p = rect_of(a.parent), r = rect_of(a.wnd);
        const int w = r.right - r.left, h = r.bottom - r.top;
        const int off = static_cast<int>(std::lround(a.offset * offset_scale));
        POINT pos{};
        switch (a.side) {
        case Side::below: pos = { p.left + off, p.bottom }; break;
        case Side::above: pos = { p.left + off, p.top - h }; break;
        case Side::right: pos = { p.right, p.top + off }; break;
        case Side::left: pos = { p.left - w, p.top + off }; break;
        }
        const RECT in = inset_of(a.wnd);
        if (pos.x != r.left || pos.y != r.top) SetWindowPos(a.wnd, nullptr, pos.x - in.left, pos.y - in.top, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    }
    g_suppress = false;
    g_layout.clear();
}

void resized(HWND wnd, const RECT& before, const RECT& after, const std::vector<HWND>& docked_before) {
    if (g_relayout) return;
    const int dy = (after.bottom - after.top) - (before.bottom - before.top);
    const int dx = (after.right - after.left) - (before.right - before.left);
    if (!dx && !dy) return;
    g_suppress = true;
    for (HWND w : docked_before) {
        if (w == wnd) continue;
        const RECT r = raw_rect(w);
        int x = r.left, y = r.top;
        if (r.top >= before.bottom) y += dy;
        if (r.left >= before.right) x += dx;
        if (x != r.left || y != r.top) SetWindowPos(w, nullptr, x, y, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    }
    g_suppress = false;
}

} // namespace wsz::docking
