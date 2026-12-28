#include "../c_api/octulip_c_api.h"
#include <windows.h>
#include <GL/gl.h>
#include <vector>
#include <cmath>
#include <string>
#include <chrono>
#include <random>
#include <algorithm>

#pragma comment(lib, "opengl32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "user32.lib")

// --- HARİTA VE KAPASİTE ---
constexpr float WORLD_HALF_SIZE = 6000.0f;
constexpr size_t FOOD_COUNT     = 5500;
constexpr size_t VIRUS_COUNT    = 35;
constexpr size_t MAX_BOT_CELLS  = 120;
constexpr size_t INITIAL_BOTS   = 50;
constexpr size_t MAX_PLAYER_CELLS = 16;
constexpr size_t TOTAL_ENTITIES = FOOD_COUNT + VIRUS_COUNT + MAX_BOT_CELLS + MAX_PLAYER_CELLS;

constexpr size_t PLAYER_START = 0;
constexpr size_t BOT_START    = MAX_PLAYER_CELLS;
constexpr size_t VIRUS_START  = BOT_START + MAX_BOT_CELLS;
constexpr size_t FOOD_START   = VIRUS_START + VIRUS_COUNT;

enum EntityType : uint8_t {
    TYPE_PLAYER = 0,
    TYPE_BOT    = 1,
    TYPE_VIRUS  = 2,
    TYPE_FOOD   = 3
};

struct alignas(64) Cell {
    float x{0.0f}, y{0.0f};
    float vx{0.0f}, vy{0.0f};
    float mass{25.0f};
    float radius{15.0f};
    float r{1.0f}, g{1.0f}, b{1.0f};
    uint8_t type{TYPE_FOOD};
    uint8_t alive{1};
    uint8_t is_bonus{0};
    uint8_t bot_id{0};
    float merge_timer{0.0f};
    float split_cooldown{0.0f};
    uint8_t pad[4];
};

std::vector<Cell> g_cells(TOTAL_ENTITIES);
bool g_running = true;
int g_win_w = 1280;
int g_win_h = 720;
bool g_fullscreen = false;
WINDOWPLACEMENT g_prev_placement = { sizeof(WINDOWPLACEMENT), 0, 0, {}, {}, {} };

float g_target_world_x = 0.0f;
float g_target_world_y = 0.0f;
float g_cam_x = 0.0f;
float g_cam_y = 0.0f;
float g_cam_zoom = 550.0f;

// 5 Çeşme: 1 Merkez (İlk 10 saniye kilitli) + 4 Köşe
struct Fountain {
    float x, y;
    float r, g, b;
    bool is_center;
    float emit_timer;
} g_fountains[5] = {
    { 0.0f,      0.0f,     1.0f, 0.85f, 0.1f, true,  0.0f }, // Merkez: 10s sonra aktif
    {-3200.0f,  3200.0f,   0.2f, 0.7f,  1.0f, false, 0.0f }, // KB
    { 3200.0f,  3200.0f,   1.0f, 0.3f,  0.4f, false, 0.0f }, // KD
    {-3200.0f, -3200.0f,   0.2f, 0.9f,  0.4f, false, 0.0f }, // GB
    { 3200.0f, -3200.0f,   0.8f, 0.4f,  1.0f, false, 0.0f }  // GD
};

struct Color { float r, g, b; };
const Color ARENA_PALETTE[] = {
    {0.95f, 0.24f, 0.36f}, {0.18f, 0.72f, 0.98f}, {0.15f, 0.88f, 0.52f},
    {1.00f, 0.70f, 0.15f}, {0.65f, 0.38f, 0.96f}, {1.00f, 0.40f, 0.70f},
    {0.08f, 0.92f, 0.82f}
};

void update_cell_radius(Cell& c) {
    if (c.type == TYPE_VIRUS) {
        c.radius = 48.0f;
        c.mass = 100.0f;
    } else if (c.type == TYPE_FOOD) {
        c.radius = c.is_bonus ? 9.5f : 4.5f;
    } else {
        c.radius = (std::max)(5.0f, std::sqrt(c.mass) * 3.3f);
    }
}

void spawn_food_random(size_t idx, std::mt19937& rng) {
    std::uniform_real_distribution<float> pos_dist(-WORLD_HALF_SIZE + 100.0f, WORLD_HALF_SIZE - 100.0f);
    std::uniform_int_distribution<size_t> col_dist(0, 6);

    auto& col = ARENA_PALETTE[col_dist(rng)];
    g_cells[idx].x = pos_dist(rng);
    g_cells[idx].y = pos_dist(rng);
    g_cells[idx].vx = 0.0f;
    g_cells[idx].vy = 0.0f;
    g_cells[idx].mass = 1.6f;
    g_cells[idx].is_bonus = 0;
    g_cells[idx].r = col.r;
    g_cells[idx].g = col.g;
    g_cells[idx].b = col.b;
    g_cells[idx].type = TYPE_FOOD;
    g_cells[idx].alive = 1;
    update_cell_radius(g_cells[idx]);
}

void spawn_food_from_fountain(size_t idx, const Fountain& f, std::mt19937& rng) {
    std::uniform_real_distribution<float> angle_dist(0.0f, 6.2831853f);
    std::uniform_real_distribution<float> spd_dist(100.0f, 260.0f);
    std::uniform_int_distribution<size_t> col_dist(0, 6);

    float angle = angle_dist(rng);
    float speed = spd_dist(rng);

    g_cells[idx].x = f.x + std::cos(angle) * 55.0f;
    g_cells[idx].y = f.y + std::sin(angle) * 55.0f;
    g_cells[idx].vx = std::cos(angle) * speed;
    g_cells[idx].vy = std::sin(angle) * speed;
    g_cells[idx].type = TYPE_FOOD;
    g_cells[idx].alive = 1;

    if (f.is_center) {
        g_cells[idx].is_bonus = 1;
        g_cells[idx].mass = 14.0f;
        g_cells[idx].r = 1.0f;
        g_cells[idx].g = 0.85f;
        g_cells[idx].b = 0.05f;
    } else {
        auto& col = ARENA_PALETTE[col_dist(rng)];
        g_cells[idx].is_bonus = 0;
        g_cells[idx].mass = 1.8f;
        g_cells[idx].r = col.r;
        g_cells[idx].g = col.g;
        g_cells[idx].b = col.b;
    }
    update_cell_radius(g_cells[idx]);
}

void spawn_virus(size_t idx, std::mt19937& rng) {
    std::uniform_real_distribution<float> pos_dist(-WORLD_HALF_SIZE * 0.9f, WORLD_HALF_SIZE * 0.9f);
    g_cells[idx].x = pos_dist(rng);
    g_cells[idx].y = pos_dist(rng);
    g_cells[idx].vx = 0.0f;
    g_cells[idx].vy = 0.0f;
    g_cells[idx].mass = 100.0f;
    g_cells[idx].r = 0.2f;
    g_cells[idx].g = 0.85f;
    g_cells[idx].b = 0.2f;
    g_cells[idx].type = TYPE_VIRUS;
    g_cells[idx].alive = 1;
    update_cell_radius(g_cells[idx]);
}

void spawn_bot(size_t idx, uint8_t bot_id, std::mt19937& rng) {
    std::uniform_real_distribution<float> pos_dist(-WORLD_HALF_SIZE * 0.85f, WORLD_HALF_SIZE * 0.85f);
    std::uniform_int_distribution<size_t> col_dist(0, 6);
    std::uniform_real_distribution<float> mass_dist(25.0f, 65.0f);

    auto& col = ARENA_PALETTE[col_dist(rng)];
    g_cells[idx].x = pos_dist(rng);
    g_cells[idx].y = pos_dist(rng);
    g_cells[idx].vx = 0.0f;
    g_cells[idx].vy = 0.0f;
    g_cells[idx].mass = mass_dist(rng);
    g_cells[idx].r = col.r;
    g_cells[idx].g = col.g;
    g_cells[idx].b = col.b;
    g_cells[idx].type = TYPE_BOT;
    g_cells[idx].alive = 1;
    g_cells[idx].bot_id = bot_id;
    g_cells[idx].merge_timer = 0.0f;
    g_cells[idx].split_cooldown = 3.0f;
    update_cell_radius(g_cells[idx]);
}

void reset_player() {
    for (size_t i = 0; i < MAX_PLAYER_CELLS; ++i) g_cells[i].alive = 0;

    g_cells[0].x = 0.0f;
    g_cells[0].y = -850.0f;
    g_cells[0].vx = 0.0f;
    g_cells[0].vy = 0.0f;
    g_cells[0].mass = 32.0f;
    g_cells[0].r = 0.12f;
    g_cells[0].g = 0.82f;
    g_cells[0].b = 1.0f;
    g_cells[0].type = TYPE_PLAYER;
    g_cells[0].alive = 1;
    g_cells[0].merge_timer = 0.0f;
    update_cell_radius(g_cells[0]);

    g_cam_x = g_cells[0].x;
    g_cam_y = g_cells[0].y;
    g_cam_zoom = 550.0f;
}

void init_world() {
    std::mt19937 rng(88888);
    reset_player();

    for (size_t i = BOT_START; i < BOT_START + MAX_BOT_CELLS; ++i) g_cells[i].alive = 0;
    for (size_t i = 0; i < INITIAL_BOTS; ++i) {
        spawn_bot(BOT_START + i, static_cast<uint8_t>(i + 1), rng);
    }
    for (size_t i = VIRUS_START; i < VIRUS_START + VIRUS_COUNT; ++i) {
        spawn_virus(i, rng);
    }
    for (size_t i = FOOD_START; i < TOTAL_ENTITIES; ++i) {
        spawn_food_random(i, rng);
    }
}

void split_player() {
    std::vector<size_t> active_indices;
    for (size_t i = 0; i < MAX_PLAYER_CELLS; ++i) {
        if (g_cells[i].alive && g_cells[i].mass >= 36.0f) active_indices.push_back(i);
    }

    for (size_t idx : active_indices) {
        for (size_t empty_idx = 0; empty_idx < MAX_PLAYER_CELLS; ++empty_idx) {
            if (!g_cells[empty_idx].alive) {
                float half_mass = g_cells[idx].mass * 0.5f;
                g_cells[idx].mass = half_mass;
                update_cell_radius(g_cells[idx]);
                g_cells[idx].merge_timer = 14.0f;

                g_cells[empty_idx] = g_cells[idx];
                g_cells[empty_idx].mass = half_mass;
                update_cell_radius(g_cells[empty_idx]);
                g_cells[empty_idx].alive = 1;
                g_cells[empty_idx].merge_timer = 14.0f;

                float dx = g_target_world_x - g_cells[idx].x;
                float dy = g_target_world_y - g_cells[idx].y;
                float dist = std::sqrt(dx * dx + dy * dy);
                if (dist > 1.0f) {
                    float dir_x = dx / dist;
                    float dir_y = dy / dist;
                    g_cells[empty_idx].x += dir_x * (g_cells[idx].radius + 14.0f);
                    g_cells[empty_idx].y += dir_y * (g_cells[idx].radius + 14.0f);
                    g_cells[empty_idx].vx = dir_x * 320.0f;
                    g_cells[empty_idx].vy = dir_y * 320.0f;
                }
                break;
            }
        }
    }
}

void split_bot(size_t bot_idx, float aim_dir_x, float aim_dir_y) {
    if (g_cells[bot_idx].mass < 55.0f || g_cells[bot_idx].split_cooldown > 0.0f) return;

    for (size_t empty_idx = BOT_START; empty_idx < BOT_START + MAX_BOT_CELLS; ++empty_idx) {
        if (!g_cells[empty_idx].alive) {
            float half_mass = g_cells[bot_idx].mass * 0.5f;
            g_cells[bot_idx].mass = half_mass;
            update_cell_radius(g_cells[bot_idx]);
            g_cells[bot_idx].merge_timer = 14.0f;
            g_cells[bot_idx].split_cooldown = 8.0f;

            g_cells[empty_idx] = g_cells[bot_idx];
            g_cells[empty_idx].mass = half_mass;
            update_cell_radius(g_cells[empty_idx]);
            g_cells[empty_idx].alive = 1;
            g_cells[empty_idx].merge_timer = 14.0f;
            g_cells[empty_idx].split_cooldown = 8.0f;

            g_cells[empty_idx].x += aim_dir_x * (g_cells[bot_idx].radius + 14.0f);
            g_cells[empty_idx].y += aim_dir_y * (g_cells[bot_idx].radius + 14.0f);
            g_cells[empty_idx].vx = aim_dir_x * 300.0f;
            g_cells[empty_idx].vy = aim_dir_y * 300.0f;
            break;
        }
    }
}

void toggle_fullscreen(HWND hwnd) {
    DWORD style = GetWindowLong(hwnd, GWL_STYLE);
    if (!g_fullscreen) {
        MONITORINFO mi = { sizeof(mi), {}, {}, 0 };
        if (GetWindowPlacement(hwnd, &g_prev_placement) &&
            GetMonitorInfo(MonitorFromWindow(hwnd, MONITOR_DEFAULTTOPRIMARY), &mi)) {
            SetWindowLong(hwnd, GWL_STYLE, style & ~WS_OVERLAPPEDWINDOW);
            SetWindowPos(hwnd, HWND_TOP,
                         mi.rcMonitor.left, mi.rcMonitor.top,
                         mi.rcMonitor.right - mi.rcMonitor.left,
                         mi.rcMonitor.bottom - mi.rcMonitor.top,
                         SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
            g_fullscreen = true;
        }
    } else {
        SetWindowLong(hwnd, GWL_STYLE, style | WS_OVERLAPPEDWINDOW);
        SetWindowPlacement(hwnd, &g_prev_placement);
        SetWindowPos(hwnd, nullptr, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER |
                     SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
        g_fullscreen = false;
    }
}

void draw_circle_bordered(float x, float y, float radius, float r, float g, float b, int segments = 24) {
    glColor3f(r, g, b);
    glBegin(GL_TRIANGLE_FAN);
    glVertex2f(x, y);
    for (int i = 0; i <= segments; ++i) {
        float theta = (i / static_cast<float>(segments)) * 6.2831853f;
        glVertex2f(x + std::cos(theta) * radius, y + std::sin(theta) * radius);
    }
    glEnd();

    glColor3f(r * 0.7f, g * 0.7f, b * 0.7f);
    glLineWidth(2.0f);
    glBegin(GL_LINE_LOOP);
    for (int i = 0; i <= segments; ++i) {
        float theta = (i / static_cast<float>(segments)) * 6.2831853f;
        glVertex2f(x + std::cos(theta) * radius, y + std::sin(theta) * radius);
    }
    glEnd();
}

void draw_spiky_virus(float x, float y, float radius, float r, float g, float b) {
    constexpr int SPIKES = 22;
    glColor3f(r, g, b);
    glBegin(GL_TRIANGLE_FAN);
    glVertex2f(x, y);
    for (int i = 0; i <= SPIKES * 2; ++i) {
        float theta = (i / static_cast<float>(SPIKES * 2)) * 6.2831853f;
        float rad = (i % 2 == 0) ? radius : (radius * 0.82f);
        glVertex2f(x + std::cos(theta) * rad, y + std::sin(theta) * rad);
    }
    glEnd();

    glColor3f(r * 0.6f, g * 0.6f, b * 0.6f);
    glLineWidth(2.5f);
    glBegin(GL_LINE_LOOP);
    for (int i = 0; i <= SPIKES * 2; ++i) {
        float theta = (i / static_cast<float>(SPIKES * 2)) * 6.2831853f;
        float rad = (i % 2 == 0) ? radius : (radius * 0.82f);
        glVertex2f(x + std::cos(theta) * rad, y + std::sin(theta) * rad);
    }
    glEnd();
}

void draw_fountain(const Fountain& f, float time_sec) {
    float core_rad = f.is_center ? 130.0f : 75.0f;
    float rot = time_sec * (f.is_center ? 1.8f : 1.2f);

    glPushMatrix();
    glTranslatef(f.x, f.y, 0.0f);

    // Merkez çeşme ilk 10 saniye devre dışıyken kırmızımsı sönük aurası olur
    bool center_charging = (f.is_center && time_sec < 10.0f);
    float fr = center_charging ? 0.85f : f.r;
    float fg = center_charging ? 0.25f : f.g;
    float fb = center_charging ? 0.20f : f.b;

    // Dış Parıltı Halkası
    glColor4f(fr, fg, fb, center_charging ? 0.15f : 0.28f);
    glBegin(GL_TRIANGLE_FAN);
    glVertex2f(0.0f, 0.0f);
    for (int i = 0; i <= 32; ++i) {
        float th = (i / 32.0f) * 6.2831853f;
        glVertex2f(std::cos(th) * core_rad * 1.45f, std::sin(th) * core_rad * 1.45f);
    }
    glEnd();

    // Dönen Enerji Halkaları
    glRotatef(rot * 57.2957f, 0.0f, 0.0f, 1.0f);
    glColor3f(fr, fg, fb);
    glLineWidth(3.0f);
    glBegin(GL_LINE_LOOP);
    for (int i = 0; i < 8; ++i) {
        float th = (i / 8.0f) * 6.2831853f;
        float r = (i % 2 == 0) ? core_rad : (core_rad * 0.7f);
        glVertex2f(std::cos(th) * r, std::sin(th) * r);
    }
    glEnd();

    // Çekirdek
    if (center_charging) {
        glColor3f(1.0f, 0.4f, 0.3f);
    } else {
        glColor3f(1.0f, 1.0f, 1.0f);
    }
    glBegin(GL_TRIANGLE_FAN);
    glVertex2f(0.0f, 0.0f);
    for (int i = 0; i <= 16; ++i) {
        float th = (i / 16.0f) * 6.2831853f;
        glVertex2f(std::cos(th) * (core_rad * 0.4f), std::sin(th) * (core_rad * 0.4f));
    }
    glEnd();

    glPopMatrix();
}

void draw_custom_cursor(float x, float y, float time_sec) {
    float size = 16.0f;
    float rot = time_sec * 2.5f;

    glPushMatrix();
    glTranslatef(x, y, 0.0f);
    glRotatef(rot * 57.2957f, 0.0f, 0.0f, 1.0f);

    glColor4f(0.18f, 0.85f, 1.0f, 0.75f);
    glLineWidth(2.0f);
    glBegin(GL_LINE_LOOP);
    for (int i = 0; i < 20; ++i) {
        float theta = (i / 20.0f) * 6.2831853f;
        glVertex2f(std::cos(theta) * size, std::sin(theta) * size);
    }
    glEnd();

    glBegin(GL_LINES);
    glVertex2f(-size * 1.5f, 0.0f); glVertex2f(-size * 0.6f, 0.0f);
    glVertex2f( size * 0.6f, 0.0f); glVertex2f( size * 1.5f, 0.0f);
    glVertex2f(0.0f, -size * 1.5f); glVertex2f(0.0f, -size * 0.6f);
    glVertex2f(0.0f,  size * 0.6f); glVertex2f(0.0f,  size * 1.5f);
    glEnd();

    glPopMatrix();
}

LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
        case WM_CLOSE:
        case WM_DESTROY:
            g_running = false;
            PostQuitMessage(0);
            return 0;
        case WM_SIZE:
            g_win_w = LOWORD(lParam);
            g_win_h = HIWORD(lParam);
            if (g_win_h == 0) g_win_h = 1;
            glViewport(0, 0, g_win_w, g_win_h);
            return 0;
        case WM_KEYDOWN:
            if (wParam == VK_ESCAPE) { g_running = false; PostQuitMessage(0); return 0; }
            if (wParam == 'R') { reset_player(); return 0; }
            if (wParam == VK_SPACE) { split_player(); return 0; }
            if (wParam == VK_F11 || (wParam == VK_RETURN && (GetKeyState(VK_MENU) & 0x8000))) {
                toggle_fullscreen(hwnd);
                return 0;
            }
            return 0;
    }
    return DefWindowProcA(hwnd, msg, wParam, lParam);
}

int main() {
    WNDCLASSA wc = {};
    wc.lpfnWndProc = WndProc;
    wc.hInstance = GetModuleHandleA(nullptr);
    wc.lpszClassName = "OctulipAgarioFountains";
    RegisterClassA(&wc);

    HWND hwnd = CreateWindowExA(
        0, "OctulipAgarioFountains", "OCTULIP Arena -- Core & Outpost Fountains",
        WS_OVERLAPPEDWINDOW | WS_VISIBLE,
        40, 40, g_win_w, g_win_h,
        nullptr, nullptr, wc.hInstance, nullptr
    );

    ShowCursor(FALSE);

    HDC hdc = GetDC(hwnd);
    PIXELFORMATDESCRIPTOR pfd = {
        sizeof(PIXELFORMATDESCRIPTOR), 1,
        PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER,
        PFD_TYPE_RGBA, 32, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        24, 8, 0, PFD_MAIN_PLANE, 0, 0, 0, 0
    };
    SetPixelFormat(hdc, ChoosePixelFormat(hdc, &pfd), &pfd);
    HGLRC hglrc = wglCreateContext(hdc);
    wglMakeCurrent(hdc, hglrc);

    glDisable(GL_DEPTH_TEST);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glEnable(GL_LINE_SMOOTH);

    init_world();
    OctulipHandle engine = octulip_create();

    std::mt19937 sim_rng(12345);
    uint32_t frame_count = 0;
    float sim_time = 0.0f;

    // Sabit Fizik Adımı
    constexpr float FIXED_STEP = 1.0f / 60.0f;
    float accumulator = 0.0f;

    auto last_time = std::chrono::high_resolution_clock::now();
    auto last_stat_time = last_time;

    size_t food_fountain_cycle = FOOD_START;

    MSG msg;
    while (g_running) {
        while (PeekMessageA(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageA(&msg);
        }

        auto current_time = std::chrono::high_resolution_clock::now();
        float frame_dt = std::chrono::duration<float>(current_time - last_time).count();
        last_time = current_time;

        if (frame_dt > 0.05f) frame_dt = 0.05f;
        accumulator += frame_dt;

        POINT mouse_pt;
        GetCursorPos(&mouse_pt);
        ScreenToClient(hwnd, &mouse_pt);

        float center_screen_x = g_win_w * 0.5f;
        float center_screen_y = g_win_h * 0.5f;
        float screen_dx = static_cast<float>(mouse_pt.x) - center_screen_x;
        float screen_dy = -(static_cast<float>(mouse_pt.y) - center_screen_y);
        float screen_dist = std::sqrt(screen_dx * screen_dx + screen_dy * screen_dy);

        float aspect = static_cast<float>(g_win_w) / static_cast<float>(g_win_h);
        g_target_world_x = g_cam_x + (screen_dx / center_screen_x) * (g_cam_zoom * aspect);
        g_target_world_y = g_cam_y + (screen_dy / center_screen_y) * g_cam_zoom;

        float move_dir_x = 0.0f, move_dir_y = 0.0f, move_intensity = 0.0f;
        constexpr float DEADZONE = 18.0f;
        if (screen_dist > DEADZONE) {
            move_dir_x = screen_dx / screen_dist;
            move_dir_y = screen_dy / screen_dist;
            move_intensity = (std::min)(1.0f, (screen_dist - DEADZONE) / 160.0f);
        }

        // --- FİZİK GÜNCELLEMESİ ---
        while (accumulator >= FIXED_STEP) {
            accumulator -= FIXED_STEP;
            sim_time += FIXED_STEP;

            // 1. ÇEŞMELERİN YEM FIRLATMASI (MERKEZ İLK 10 SANİYE DEVRE DIŞI)
            for (auto& f : g_fountains) {
                // Merkez fountain ilk 10 saniye beklemede kalır
                if (f.is_center && sim_time < 10.0f) {
                    continue;
                }

                f.emit_timer += FIXED_STEP;
                float emit_interval = f.is_center ? 0.07f : 0.04f;

                if (f.emit_timer >= emit_interval) {
                    f.emit_timer = 0.0f;
                    spawn_food_from_fountain(food_fountain_cycle, f, sim_rng);
                    food_fountain_cycle++;
                    if (food_fountain_cycle >= TOTAL_ENTITIES) food_fountain_cycle = FOOD_START;
                }
            }

            // Fırlatılan yemlerin aerodinamik süzülmesi
            for (size_t f = FOOD_START; f < TOTAL_ENTITIES; ++f) {
                if (!g_cells[f].alive) continue;
                if (std::abs(g_cells[f].vx) > 0.1f || std::abs(g_cells[f].vy) > 0.1f) {
                    g_cells[f].x += g_cells[f].vx * FIXED_STEP;
                    g_cells[f].y += g_cells[f].vy * FIXED_STEP;
                    g_cells[f].vx *= 0.96f;
                    g_cells[f].vy *= 0.96f;
                }
            }

            // 2. OYUNCU HAREKETİ (HIZLAR CANLANDIRILDI)
            float p_cx = 0.0f, p_cy = 0.0f;
            int p_active = 0;
            float p_mass_total = 0.0f;

            for (size_t p = 0; p < MAX_PLAYER_CELLS; ++p) {
                if (!g_cells[p].alive) continue;
                p_active++;
                p_mass_total += g_cells[p].mass;
                p_cx += g_cells[p].x;
                p_cy += g_cells[p].y;

                if (g_cells[p].merge_timer > 0.0f) g_cells[p].merge_timer -= FIXED_STEP;

                // Dengelenmiş Çevik Taban Hız Formülü
                float base_speed = (std::max)(45.0f, 165.0f / std::pow(g_cells[p].mass, 0.16f));

                if (move_intensity > 0.0f) {
                    float desired_vx = move_dir_x * base_speed * move_intensity;
                    float desired_vy = move_dir_y * base_speed * move_intensity;
                    // Tepki hızını artır
                    g_cells[p].vx += (desired_vx - g_cells[p].vx) * 0.16f;
                    g_cells[p].vy += (desired_vy - g_cells[p].vy) * 0.16f;
                } else {
                    g_cells[p].vx *= 0.94f;
                    g_cells[p].vy *= 0.94f;
                }

                g_cells[p].x += g_cells[p].vx * FIXED_STEP;
                g_cells[p].y += g_cells[p].vy * FIXED_STEP;
                g_cells[p].x = (std::clamp)(g_cells[p].x, -WORLD_HALF_SIZE, WORLD_HALF_SIZE);
                g_cells[p].y = (std::clamp)(g_cells[p].y, -WORLD_HALF_SIZE, WORLD_HALF_SIZE);
                update_cell_radius(g_cells[p]);
            }

            // Oyuncu Parçalarının İtişi ve Birleşmesi
            for (size_t i = 0; i < MAX_PLAYER_CELLS; ++i) {
                if (!g_cells[i].alive) continue;
                for (size_t j = i + 1; j < MAX_PLAYER_CELLS; ++j) {
                    if (!g_cells[j].alive) continue;

                    float dx = g_cells[j].x - g_cells[i].x;
                    float dy = g_cells[j].y - g_cells[i].y;
                    float dist = std::sqrt(dx * dx + dy * dy);
                    float total_r = g_cells[i].radius + g_cells[j].radius;

                    if (dist < total_r && dist > 0.001f) {
                        if (g_cells[i].merge_timer <= 0.0f && g_cells[j].merge_timer <= 0.0f) {
                            g_cells[i].mass += g_cells[j].mass;
                            update_cell_radius(g_cells[i]);
                            g_cells[j].alive = 0;
                        } else {
                            float overlap = 0.5f * (total_r - dist);
                            float nx = dx / dist, ny = dy / dist;
                            g_cells[i].x -= nx * overlap; g_cells[i].y -= ny * overlap;
                            g_cells[j].x += nx * overlap; g_cells[j].y += ny * overlap;
                        }
                    }
                }
            }

            if (p_active > 0) {
                p_cx /= p_active; p_cy /= p_active;
                g_cam_x += (p_cx - g_cam_x) * 0.09f;
                g_cam_y += (p_cy - g_cam_y) * 0.09f;
                float target_zoom = 500.0f + std::pow(p_mass_total, 0.56f) * 36.0f;
                g_cam_zoom += (target_zoom - g_cam_zoom) * 0.06f;
            }

            // 3. BOT HAREKETİ VE YAPAY ZEKA (HIZLAR CANLANDIRILDI)
            #pragma omp parallel for schedule(static, 8)
            for (int i = BOT_START; i < static_cast<int>(BOT_START + MAX_BOT_CELLS); ++i) {
                if (!g_cells[i].alive) continue;

                if (g_cells[i].merge_timer > 0.0f)    g_cells[i].merge_timer -= FIXED_STEP;
                if (g_cells[i].split_cooldown > 0.0f) g_cells[i].split_cooldown -= FIXED_STEP;

                float bx = g_cells[i].x, by = g_cells[i].y;
                float b_mass = g_cells[i].mass;
                float b_rad  = g_cells[i].radius;
                float b_speed = (std::max)(42.0f, 155.0f / std::pow(b_mass, 0.16f));

                float threat_x = 0.0f, threat_y = 0.0f;
                int threats = 0;

                // Kaçış
                for (size_t hunter = 0; hunter < BOT_START + MAX_BOT_CELLS; ++hunter) {
                    if (hunter == static_cast<size_t>(i) || !g_cells[hunter].alive) continue;
                    if (hunter >= BOT_START && g_cells[hunter].bot_id == g_cells[i].bot_id) continue;

                    if (g_cells[hunter].mass > b_mass * 1.15f) {
                        float tdx = g_cells[hunter].x - bx, tdy = g_cells[hunter].y - by;
                        float dist = std::sqrt(tdx * tdx + tdy * tdy);
                        float danger_dist = g_cells[hunter].radius * 4.0f + 120.0f;

                        if (dist < danger_dist && dist > 1.0f) {
                            float weight = (danger_dist - dist) / danger_dist;
                            threat_x -= (tdx / dist) * weight * 3.5f;
                            threat_y -= (tdy / dist) * weight * 3.5f;
                            threats++;
                        }
                    }
                }

                // Virüslerden Kaçınma
                if (b_mass > 115.0f) {
                    for (size_t v = VIRUS_START; v < VIRUS_START + VIRUS_COUNT; ++v) {
                        float vdx = g_cells[v].x - bx, vdy = g_cells[v].y - by;
                        float vdist = std::sqrt(vdx * vdx + vdy * vdy);
                        if (vdist < (b_rad + g_cells[v].radius + 70.0f)) {
                            threat_x -= (vdx / vdist) * 4.0f;
                            threat_y -= (vdy / vdist) * 4.0f;
                            threats++;
                        }
                    }
                }

                float steer_x = 0.0f, steer_y = 0.0f;

                if (threats > 0) {
                    steer_x = threat_x; steer_y = threat_y;
                } else {
                    float best_prey_dist = 1e9f;
                    float hunt_x = 0.0f, hunt_y = 0.0f;
                    bool found_prey = false, can_split = false;

                    for (size_t prey = 0; prey < BOT_START + MAX_BOT_CELLS; ++prey) {
                        if (prey == static_cast<size_t>(i) || !g_cells[prey].alive) continue;
                        if (prey >= BOT_START && g_cells[prey].bot_id == g_cells[i].bot_id) continue;

                        if (b_mass > g_cells[prey].mass * 1.18f) {
                            float pdx = g_cells[prey].x - bx, pdy = g_cells[prey].y - by;
                            float pdist = std::sqrt(pdx * pdx + pdy * pdy);
                            if (pdist < 420.0f && pdist < best_prey_dist) {
                                best_prey_dist = pdist;
                                hunt_x = pdx + g_cells[prey].vx * 0.35f;
                                hunt_y = pdy + g_cells[prey].vy * 0.35f;
                                found_prey = true;
                                if ((b_mass * 0.5f) > g_cells[prey].mass * 1.18f && pdist > 130.0f && pdist < 260.0f) {
                                    can_split = true;
                                }
                            }
                        }
                    }

                    if (found_prey) {
                        steer_x = hunt_x; steer_y = hunt_y;
                        if (can_split && g_cells[i].split_cooldown <= 0.0f) {
                            float h_len = std::sqrt(hunt_x * hunt_x + hunt_y * hunt_y);
                            if (h_len > 1.0f) {
                                #pragma omp critical
                                {
                                    split_bot(i, hunt_x / h_len, hunt_y / h_len);
                                }
                            }
                        }
                    } else {
                        // Merkez veya çeşmelere yönelme (Merkez açıksa oraya, kapalıysa en yakın köşe çeşmesine)
                        float target_fx = 0.0f, target_fy = 0.0f;
                        if (sim_time < 10.0f) {
                            // En yakın köşe çeşmesini seç
                            target_fx = (bx > 0) ? 3200.0f : -3200.0f;
                            target_fy = (by > 0) ? 3200.0f : -3200.0f;
                        }
                        float cdx = target_fx - bx, cdy = target_fy - by;
                        float cdist = std::sqrt(cdx * cdx + cdy * cdy);
                        if (cdist > 250.0f) {
                            steer_x = cdx / cdist;
                            steer_y = cdy / cdist;
                        }
                    }
                }

                // Sınır Duvarları
                constexpr float WALL_MARGIN = 400.0f;
                if (bx > WORLD_HALF_SIZE - WALL_MARGIN)  steer_x -= 3.0f * ((bx - (WORLD_HALF_SIZE - WALL_MARGIN)) / WALL_MARGIN);
                if (bx < -WORLD_HALF_SIZE + WALL_MARGIN) steer_x += 3.0f * (((-WORLD_HALF_SIZE + WALL_MARGIN) - bx) / WALL_MARGIN);
                if (by > WORLD_HALF_SIZE - WALL_MARGIN)  steer_y -= 3.0f * ((by - (WORLD_HALF_SIZE - WALL_MARGIN)) / WALL_MARGIN);
                if (by < -WORLD_HALF_SIZE + WALL_MARGIN) steer_y += 3.0f * (((-WORLD_HALF_SIZE + WALL_MARGIN) - by) / WALL_MARGIN);

                float s_len = std::sqrt(steer_x * steer_x + steer_y * steer_y);
                if (s_len > 0.001f) {
                    float target_vx = (steer_x / s_len) * b_speed;
                    float target_vy = (steer_y / s_len) * b_speed;
                    g_cells[i].vx += (target_vx - g_cells[i].vx) * 0.14f;
                    g_cells[i].vy += (target_vy - g_cells[i].vy) * 0.14f;
                }

                g_cells[i].x += g_cells[i].vx * FIXED_STEP;
                g_cells[i].y += g_cells[i].vy * FIXED_STEP;
                g_cells[i].x = (std::clamp)(g_cells[i].x, -WORLD_HALF_SIZE, WORLD_HALF_SIZE);
                g_cells[i].y = (std::clamp)(g_cells[i].y, -WORLD_HALF_SIZE, WORLD_HALF_SIZE);
                update_cell_radius(g_cells[i]);
            }

            // Bot Parçalarının Birleşmesi
            for (size_t i = BOT_START; i < BOT_START + MAX_BOT_CELLS; ++i) {
                if (!g_cells[i].alive) continue;
                for (size_t j = i + 1; j < BOT_START + MAX_BOT_CELLS; ++j) {
                    if (!g_cells[j].alive || g_cells[i].bot_id != g_cells[j].bot_id) continue;

                    float dx = g_cells[j].x - g_cells[i].x, dy = g_cells[j].y - g_cells[i].y;
                    float dist = std::sqrt(dx * dx + dy * dy);
                    float total_r = g_cells[i].radius + g_cells[j].radius;

                    if (dist < total_r && dist > 0.001f) {
                        if (g_cells[i].merge_timer <= 0.0f && g_cells[j].merge_timer <= 0.0f) {
                            g_cells[i].mass += g_cells[j].mass;
                            update_cell_radius(g_cells[i]);
                            g_cells[j].alive = 0;
                        } else {
                            float overlap = 0.5f * (total_r - dist);
                            float nx = dx / dist, ny = dy / dist;
                            g_cells[i].x -= nx * overlap; g_cells[i].y -= ny * overlap;
                            g_cells[j].x += nx * overlap; g_cells[j].y += ny * overlap;
                        }
                    }
                }
            }

            // 4. BESLENME & ÇARPIŞMA
            for (size_t eater = 0; eater < BOT_START + MAX_BOT_CELLS; ++eater) {
                if (!g_cells[eater].alive) continue;
                float ex = g_cells[eater].x, ey = g_cells[eater].y, er = g_cells[eater].radius;

                for (size_t f = FOOD_START; f < TOTAL_ENTITIES; ++f) {
                    if (!g_cells[f].alive) continue;
                    float fdx = ex - g_cells[f].x, fdy = ey - g_cells[f].y;
                    if (std::abs(fdx) > er || std::abs(fdy) > er) continue;

                    if (fdx * fdx + fdy * fdy < er * er) {
                        g_cells[eater].mass += g_cells[f].mass;
                        update_cell_radius(g_cells[eater]);
                        spawn_food_random(f, sim_rng);
                    }
                }
            }

            // Virüs Patlaması
            for (size_t c = 0; c < BOT_START + MAX_BOT_CELLS; ++c) {
                if (!g_cells[c].alive) continue;
                for (size_t v = VIRUS_START; v < VIRUS_START + VIRUS_COUNT; ++v) {
                    float vdx = g_cells[c].x - g_cells[v].x, vdy = g_cells[c].y - g_cells[v].y;
                    float dist = std::sqrt(vdx * vdx + vdy * vdy);

                    if (g_cells[c].mass > 118.0f && dist < (g_cells[c].radius + g_cells[v].radius * 0.45f)) {
                        if (c < MAX_PLAYER_CELLS) {
                            split_player(); split_player();
                        } else {
                            g_cells[c].mass *= 0.5f;
                            update_cell_radius(g_cells[c]);
                        }
                        spawn_virus(v, sim_rng);
                        break;
                    }
                }
            }

            // Hücre Yutma
            for (size_t i = 0; i < BOT_START + MAX_BOT_CELLS; ++i) {
                if (!g_cells[i].alive) continue;
                for (size_t j = 0; j < BOT_START + MAX_BOT_CELLS; ++j) {
                    if (i == j || !g_cells[j].alive) continue;
                    if (i < MAX_PLAYER_CELLS && j < MAX_PLAYER_CELLS) continue;
                    if (i >= BOT_START && j >= BOT_START && g_cells[i].bot_id == g_cells[j].bot_id) continue;

                    if (g_cells[i].mass > g_cells[j].mass * 1.15f) {
                        float dx = g_cells[i].x - g_cells[j].x, dy = g_cells[i].y - g_cells[j].y;
                        float d2 = dx * dx + dy * dy;
                        float eat_thresh = g_cells[i].radius * 0.82f;

                        if (d2 < eat_thresh * eat_thresh) {
                            g_cells[i].mass += g_cells[j].mass * 0.82f;
                            update_cell_radius(g_cells[i]);

                            if (j < MAX_PLAYER_CELLS) g_cells[j].alive = 0;
                            else spawn_bot(j, g_cells[j].bot_id, sim_rng);
                        }
                    }
                }
            }
        }

        // --- RENDER DÖNGÜSÜ ---
        glClearColor(0.06f, 0.07f, 0.09f, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT);

        glMatrixMode(GL_PROJECTION);
        glLoadIdentity();
        glOrtho(-g_cam_zoom * aspect, g_cam_zoom * aspect, -g_cam_zoom, g_cam_zoom, -1.0, 1.0);

        glMatrixMode(GL_MODELVIEW);
        glLoadIdentity();
        glTranslatef(-g_cam_x, -g_cam_y, 0.0f);

        // Arka Plan Izgarası
        glColor4f(0.12f, 0.14f, 0.17f, 0.45f);
        glLineWidth(1.0f);
        glBegin(GL_LINES);
        for (float x = -WORLD_HALF_SIZE; x <= WORLD_HALF_SIZE; x += 150.0f) {
            glVertex2f(x, -WORLD_HALF_SIZE); glVertex2f(x, WORLD_HALF_SIZE);
        }
        for (float y = -WORLD_HALF_SIZE; y <= WORLD_HALF_SIZE; y += 150.0f) {
            glVertex2f(-WORLD_HALF_SIZE, y); glVertex2f(WORLD_HALF_SIZE, y);
        }
        glEnd();

        // 5 Çeşme
        for (const auto& f : g_fountains) {
            draw_fountain(f, sim_time);
        }

        // Dış Sınır Duvarı
        glColor3f(0.9f, 0.2f, 0.28f);
        glLineWidth(3.5f);
        glBegin(GL_LINE_LOOP);
        glVertex2f(-WORLD_HALF_SIZE, -WORLD_HALF_SIZE);
        glVertex2f( WORLD_HALF_SIZE, -WORLD_HALF_SIZE);
        glVertex2f( WORLD_HALF_SIZE,  WORLD_HALF_SIZE);
        glVertex2f(-WORLD_HALF_SIZE,  WORLD_HALF_SIZE);
        glEnd();

        // Yemler
        for (size_t f = FOOD_START; f < TOTAL_ENTITIES; ++f) {
            if (!g_cells[f].alive) continue;
            if (std::abs(g_cells[f].x - g_cam_x) > g_cam_zoom * aspect + 40.0f ||
                std::abs(g_cells[f].y - g_cam_y) > g_cam_zoom + 40.0f) continue;

            if (g_cells[f].is_bonus) {
                draw_circle_bordered(g_cells[f].x, g_cells[f].y, g_cells[f].radius * 1.35f, 1.0f, 0.6f, 0.0f, 12);
                draw_circle_bordered(g_cells[f].x, g_cells[f].y, g_cells[f].radius, 1.0f, 0.88f, 0.1f, 12);
            } else {
                draw_circle_bordered(g_cells[f].x, g_cells[f].y, g_cells[f].radius,
                                     g_cells[f].r, g_cells[f].g, g_cells[f].b, 8);
            }
        }

        // Virüsler
        for (size_t v = VIRUS_START; v < VIRUS_START + VIRUS_COUNT; ++v) {
            if (!g_cells[v].alive) continue;
            draw_spiky_virus(g_cells[v].x, g_cells[v].y, g_cells[v].radius,
                             g_cells[v].r, g_cells[v].g, g_cells[v].b);
        }

        // Botlar
        for (size_t i = BOT_START; i < BOT_START + MAX_BOT_CELLS; ++i) {
            if (!g_cells[i].alive) continue;
            if (std::abs(g_cells[i].x - g_cam_x) > g_cam_zoom * aspect + 120.0f ||
                std::abs(g_cells[i].y - g_cam_y) > g_cam_zoom + 120.0f) continue;

            draw_circle_bordered(g_cells[i].x, g_cells[i].y, g_cells[i].radius,
                                 g_cells[i].r, g_cells[i].g, g_cells[i].b, 24);
        }

        // Oyuncu Hücreleri
        for (size_t p = 0; p < MAX_PLAYER_CELLS; ++p) {
            if (!g_cells[p].alive) continue;
            draw_circle_bordered(g_cells[p].x, g_cells[p].y, g_cells[p].radius * 1.05f, 1.0f, 1.0f, 1.0f, 32);
            draw_circle_bordered(g_cells[p].x, g_cells[p].y, g_cells[p].radius,
                                 g_cells[p].r, g_cells[p].g, g_cells[p].b, 32);
        }

        // Özel Neon Nişangah
        draw_custom_cursor(g_target_world_x, g_target_world_y, sim_time);

        SwapBuffers(hdc);
        frame_count++;

        auto now = std::chrono::high_resolution_clock::now();
        double stat_elapsed = std::chrono::duration<double>(now - last_stat_time).count();
        if (stat_elapsed >= 0.15) {
            double fps = frame_count / stat_elapsed;
            std::string core_status = (sim_time < 10.0f) ?
                ("CORE ACTIVATING IN: " + std::to_string(static_cast<int>(10.0f - sim_time) + 1) + "s") :
                "CORE ACTIVE (MEGA FOUNTAIN)";

            std::string title = "OCTULIP Arena | " + core_status +
                                " | FPS: " + std::to_string(static_cast<int>(fps)) +
                                " | [F11] Fullscreen [Space] Split [R] Respawn";
            SetWindowTextA(hwnd, title.c_str());
            frame_count = 0;
            last_stat_time = now;
        }
    }

    ShowCursor(TRUE);
    octulip_destroy(engine);
    wglMakeCurrent(nullptr, nullptr);
    wglDeleteContext(hglrc);
    ReleaseDC(hwnd, hdc);
    DestroyWindow(hwnd);
    return 0;
}
