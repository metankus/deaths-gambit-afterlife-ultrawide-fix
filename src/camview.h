// The camera as the game's own zoom code sees it, and as the mod shows it. Pure arithmetic, tested by tests\host.cpp.
//
// Everything in the game that sizes the camera (statue zoom, boss arenas, death zoom...) is written for a 16:9
// view: it steps the width by 2 and the height by 1, computes height = width / (16/9), stops at fixed widths. Fed
// with the widened width it stops too early, never settles, or runs away. So that code always gets the 16:9 view
// (ToGame) and only the finished result is widened (ToReal).
#pragma once
#include <algorithm>
#include <cmath>

namespace camview {
constexpr double k169 = 16.0 / 9.0;
struct View { double x, y, w, h; };

// The 16:9 view in the middle of the real one.
inline View ToGame(const View& real, double gameW) { return { real.x + (real.w - gameW) / 2, real.y, gameW, real.h }; }

// The view to show: same height, window aspect T, same centre. Rooms narrower than that keep 16:9 (pillarbox).
inline View ToReal(const View& game, double T, double roomW) {
    double w = std::round(game.h * T);
    if (roomW > 0 && roomW + 0.5 < w) w = std::fabs(game.w / game.h - k169) <= 0.25 ? std::round(game.h * k169) : game.w;
    double x = game.x - (w - game.w) / 2;
    // The game keeps its view inside the room; so does the wider one. A view the game itself puts outside stays there.
    if (roomW >= w && game.x > -1 && game.x + game.w < roomW + 1) x = std::max(0.0, std::min(x, roomW - w));
    return { x, game.y, w, game.h };
}
} // namespace camview
