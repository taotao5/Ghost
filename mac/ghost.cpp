// 幽灵与地下城 —— macOS / Linux 终端版（ncurses，单线程游戏循环）
//
// 编译（macOS）： clang++ -std=c++17 -O2 ghost.cpp -o ghost -lncurses
// 编译（Linux）： g++ -std=c++17 -O2 ghost.cpp -o ghost -lncursesw
// 运行：          ./ghost
//
// 玩法：方向键 / WASD 移动，可以推石头；x 花 1$ 在面朝方向的前一格放一块石头；
//       幽灵寿命到了会变成宝石，捡宝石 +1$；幽灵碰到你或城门就输；
//       熬到所有幽灵（最后一只是会追人的 Boss）都消失就过关。

#include <ncurses.h>

#include <algorithm>
#include <chrono>
#include <clocale>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <vector>

namespace {

using Clock = std::chrono::steady_clock;
using Ms = std::chrono::milliseconds;

// ---------- 可调参数 ----------
const int M = 20;                    // 地图边长
const int kSpawnX = 10, kSpawnY = 1; // 幽灵出生点
const int kGateX = 10, kGateY = M - 2;   // 城门
const int kStartX = 9, kStartY = M - 2;  // 玩家出生点
const int kGhostLife = 100;          // 幽灵寿命（tick 数）
const int kStartWealth = 10;
const int kBossMoveEvery = 2;         // Boss 每几个 tick 走一步（1 = 和普通幽灵一样快）
const Ms kGhostTick{200};            // 幽灵每 200ms 走一步
const Ms kRockLifetime{50000};       // 每 50 秒清一次石头
const int kMaxGhosts = 60;

enum Cell { Empty, Wall, Ruby, Rock };
enum Dir { Up, Down, Left, Right };
const int DX[] = {0, 0, -1, 1};
const int DY[] = {-1, 1, 0, 0};

enum ColorId {
    cBorder = 1, cBrick, cRock, cRuby, cGhost, cBoss, cPlayer, cGate,
    cTextYellow, cTextGreen, cTextMagenta, cTextRed,
};

struct Ghost {
    int x = kSpawnX, y = kSpawnY;
    Dir dir = Down;
    int life = kGhostLife;
    bool released = false;
    bool alive = true;
    bool boss = false;
    int wait = 0;  // Boss 用：距离上次移动过了几个 tick
};

enum class State { Playing, Won, Lost };

class Game {
public:
    Game() : rng_(std::random_device{}()) { startLevel(); }

    void restart() {
        level_ = 1;
        score_ = 0;
        wealth_ = kStartWealth;
        startLevel();
    }

    void nextLevel() {
        ++level_;
        startLevel();
    }

    State state() const { return state_; }

    // 推进时间：放幽灵、幽灵移动、清石头
    void update() {
        if (state_ != State::Playing) return;
        const auto now = Clock::now();

        if (released_ < static_cast<int>(ghosts_.size()) && now >= nextRelease_) {
            ghosts_[released_++].released = true;
            nextRelease_ = now + releaseInterval();
        }
        if (now >= nextRockClear_) {
            for (auto& row : map_)
                for (auto& c : row)
                    if (c == Rock) c = Empty;
            nextRockClear_ = now + kRockLifetime;
        }
        while (state_ == State::Playing && now >= nextGhostTick_) {
            tickGhosts();
            nextGhostTick_ += kGhostTick;
        }
    }

    void movePlayer(Dir d) {
        if (state_ != State::Playing) return;
        facing_ = d;  // 即使被挡住没走动，也会转向
        const int tx = px_ + DX[d], ty = py_ + DY[d];
        if (isGate(tx, ty)) return;
        Cell& target = map_[ty][tx];
        if (target == Wall) return;
        if (target == Rock) {
            const int rx = tx + DX[d], ry = ty + DY[d];
            if (map_[ry][rx] != Empty || isGate(rx, ry) || ghostAt(rx, ry)) return;
            map_[ry][rx] = Rock;
            target = Empty;
        } else if (target == Ruby) {
            ++wealth_;
            target = Empty;
        }
        px_ = tx;
        py_ = ty;
        if (ghostAt(px_, py_)) state_ = State::Lost;
    }

    void produceRock() {
        if (state_ != State::Playing || wealth_ <= 0) return;
        const int rx = px_ + DX[facing_], ry = py_ + DY[facing_];
        if (map_[ry][rx] != Empty || isGate(rx, ry) || ghostAt(rx, ry)) return;
        map_[ry][rx] = Rock;
        --wealth_;
    }

    void draw() const {
        erase();
        for (int y = 0; y < M; ++y) {
            for (int x = 0; x < M; ++x) {
                const bool border = (x == 0 || y == 0 || x == M - 1 || y == M - 1);
                switch (map_[y][x]) {
                    case Wall: put(x, y, border ? cBorder : cBrick, "  "); break;
                    case Rock: put(x, y, cRock, "[]"); break;
                    case Ruby: put(x, y, cRuby, "<>", A_BOLD); break;
                    case Empty: break;
                }
            }
        }
        put(kGateX, kGateY, cGate, "][", A_BOLD);
        for (const auto& g : ghosts_) {
            if (!g.released || !g.alive) continue;
            if (g.boss) put(g.x, g.y, cBoss, "OO", A_BOLD);
            else put(g.x, g.y, cGhost, "oo");
        }
        put(px_, py_, cPlayer, "^^", A_BOLD);
        drawSidePanel();
        if (state_ != State::Playing) drawBanner();
        refresh();
    }

private:
    int level_ = 1;
    int score_ = 0;
    int wealth_ = kStartWealth;
    State state_ = State::Playing;
    Cell map_[M][M] = {};
    int px_ = kStartX, py_ = kStartY;
    Dir facing_ = Up;  // 玩家朝向，决定石头放在哪
    std::vector<Ghost> ghosts_;
    int released_ = 0;
    Clock::time_point nextRelease_, nextGhostTick_, nextRockClear_;
    std::mt19937 rng_;

    int rnd(int n) { return std::uniform_int_distribution<int>(0, n - 1)(rng_); }

    // 关卡越高放幽灵越快：5s、4.5s、4s … 最低 1.5s
    Ms releaseInterval() const {
        return Ms(std::max(1500, 5000 - 500 * (level_ - 1)));
    }

    static bool isGate(int x, int y) { return x == kGateX && y == kGateY; }

    bool ghostAt(int x, int y) const {
        for (const auto& g : ghosts_)
            if (g.released && g.alive && g.x == x && g.y == y) return true;
        return false;
    }

    void startLevel() {
        buildMap();
        px_ = kStartX;
        py_ = kStartY;
        facing_ = Up;
        state_ = State::Playing;

        const int count = std::min(kMaxGhosts, 5 + 3 * (level_ - 1));
        ghosts_.assign(count, Ghost{});
        for (auto& g : ghosts_) g.dir = static_cast<Dir>(rnd(4));
        ghosts_.back().boss = true;
        released_ = 0;

        const auto now = Clock::now();
        nextRelease_ = now;  // 第一只立刻出场
        nextGhostTick_ = now + kGhostTick;
        nextRockClear_ = now + kRockLifetime;
    }

    void buildMap() {
        for (int y = 0; y < M; ++y) {
            for (int x = 0; x < M; ++x) {
                Cell c = Empty;
                if (x == 0 || y == 0 || x == M - 1 || y == M - 1) {
                    c = Wall;
                } else if (y <= 14) {
                    if (rnd(10) == 0) c = Wall;
                } else if (x <= 4 || x >= 16) {
                    if (rnd(7) == 0) c = Wall;
                }
                map_[y][x] = c;
            }
        }
        // 保证出生点和它下方是通的，幽灵不会一出生就被封死
        map_[kSpawnY][kSpawnX] = Empty;
        map_[kSpawnY + 1][kSpawnX] = Empty;
        map_[kGateY][kGateX] = Empty;
        map_[kStartY][kStartX] = Empty;
    }

    bool ghostBlocked(int x, int y, Dir d) const {
        return map_[y + DY[d]][x + DX[d]] != Empty;
    }

    // 从没被挡住的方向里随机挑一个；四面全堵返回 false
    bool randomFreeDir(const Ghost& g, Dir& out) {
        Dir free[4];
        int n = 0;
        for (int d = 0; d < 4; ++d)
            if (!ghostBlocked(g.x, g.y, static_cast<Dir>(d))) free[n++] = static_cast<Dir>(d);
        if (n == 0) return false;
        out = free[rnd(n)];
        return true;
    }

    // Boss：优先沿距离差更大的轴靠近玩家，被挡就换另一条轴
    void aimBoss(Ghost& g) {
        const int dx = px_ - g.x, dy = py_ - g.y;
        const Dir horiz = dx > 0 ? Right : Left;
        const Dir vert = dy > 0 ? Down : Up;
        Dir first = horiz, second = vert;
        if (std::abs(dy) > std::abs(dx)) std::swap(first, second);
        if (!ghostBlocked(g.x, g.y, first)) g.dir = first;
        else if (!ghostBlocked(g.x, g.y, second)) g.dir = second;
    }

    void tickGhosts() {
        for (auto& g : ghosts_) {
            if (!g.released || !g.alive) continue;

            if (g.life <= 0) {  // 寿命到了，变成宝石
                g.alive = false;
                if (map_[g.y][g.x] == Empty) map_[g.y][g.x] = Ruby;
                score_ += 5;
                continue;
            }
            --g.life;

            if (g.boss) {
                if (++g.wait < kBossMoveEvery) continue;  // Boss 走得比普通幽灵慢
                g.wait = 0;
                aimBoss(g);
            }
            if (ghostBlocked(g.x, g.y, g.dir)) {
                // 和原版一样：撞墙这一拍只转向、不移动
                Dir d;
                if (randomFreeDir(g, d)) g.dir = d;
                continue;
            }
            g.x += DX[g.dir];
            g.y += DY[g.dir];
            if ((g.x == px_ && g.y == py_) || isGate(g.x, g.y)) {
                state_ = State::Lost;
                return;
            }
        }
        if (released_ == static_cast<int>(ghosts_.size()) &&
            std::none_of(ghosts_.begin(), ghosts_.end(),
                         [](const Ghost& g) { return g.alive; })) {
            state_ = State::Won;
        }
    }

    static void put(int x, int y, int color, const char* s, attr_t extra = 0) {
        attron(COLOR_PAIR(color) | extra);
        mvaddstr(y, 2 * x, s);
        attroff(COLOR_PAIR(color) | extra);
    }

    static void text(int y, int x, int color, const char* fmt, int v = 0) {
        attron(COLOR_PAIR(color) | A_BOLD);
        mvprintw(y, x, fmt, v);
        attroff(COLOR_PAIR(color) | A_BOLD);
    }

    void drawSidePanel() const {
        const int col = 2 * M + 4;
        int remaining = 0;
        for (const auto& g : ghosts_) remaining += g.alive ? 1 : 0;
        text(2, col, cTextYellow, "第 %d 关", level_);
        text(4, col, cTextMagenta, "分数：%d", score_);
        text(6, col, cTextGreen, "金钱：%d$", wealth_);
        text(8, col, cTextRed, "剩余幽灵：%d", remaining);
        text(11, col, cTextGreen, "方向键 / WASD  移动");
        text(12, col, cTextGreen, "x  花 1$ 在面前放石头");
        text(13, col, cTextGreen, "q  退出");
    }

    void drawBanner() const {
        const bool won = state_ == State::Won;
        text(9, 12, cTextRed, won ? "   恭喜通关！   " : "    游戏结束    ");
        text(10, 12, cTextRed, won ? " Enter 进入下一关 " : " Enter 重新开始 ");
        text(11, 12, cTextRed, "   q / Esc 退出   ");
    }
};

void initColors() {
    start_color();
    use_default_colors();
    init_pair(cBorder, COLOR_WHITE, COLOR_BLUE);
    init_pair(cBrick, COLOR_WHITE, COLOR_RED);
    init_pair(cRock, COLOR_WHITE, COLOR_MAGENTA);
    init_pair(cRuby, COLOR_GREEN, -1);
    init_pair(cGhost, COLOR_BLACK, COLOR_CYAN);
    init_pair(cBoss, COLOR_WHITE, COLOR_RED);
    init_pair(cPlayer, COLOR_BLACK, COLOR_YELLOW);
    init_pair(cGate, COLOR_YELLOW, -1);
    init_pair(cTextYellow, COLOR_YELLOW, -1);
    init_pair(cTextGreen, COLOR_GREEN, -1);
    init_pair(cTextMagenta, COLOR_MAGENTA, -1);
    init_pair(cTextRed, COLOR_RED, -1);
}

}  // namespace

int main() {
    std::setlocale(LC_ALL, "");
    setenv("ESCDELAY", "25", 0);  // 让 Esc 立刻生效
    initscr();
    cbreak();
    noecho();
    keypad(stdscr, TRUE);
    curs_set(0);
    timeout(10);  // getch 最多等 10ms，游戏循环不阻塞

    if (LINES < M || COLS < 2 * M + 26) {
        endwin();
        std::fprintf(stderr, "终端窗口太小，至少需要 %d 列 x %d 行。\n", 2 * M + 26, M);
        return 1;
    }
    if (has_colors()) initColors();

    Game game;
    for (bool running = true; running;) {
        const int ch = getch();
        const bool over = game.state() != State::Playing;
        switch (ch) {
            case KEY_UP: case 'w': case 'W': game.movePlayer(Up); break;
            case KEY_DOWN: case 's': case 'S': game.movePlayer(Down); break;
            case KEY_LEFT: case 'a': case 'A': game.movePlayer(Left); break;
            case KEY_RIGHT: case 'd': case 'D': game.movePlayer(Right); break;
            case 'x': case 'X': game.produceRock(); break;
            case '\n': case '\r': case KEY_ENTER:
                if (game.state() == State::Won) game.nextLevel();
                else if (game.state() == State::Lost) game.restart();
                break;
            case 27:
                if (over) running = false;
                break;
            case 'q': case 'Q': running = false; break;
            default: break;
        }
        game.update();
        game.draw();
    }
    endwin();
    return 0;
}