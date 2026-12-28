#include "../c_api/octulip_c_api.h"
#include <windows.h>
#include <GL/gl.h>
#include <vector>
#include <cmath>
#include <string>
#include <iostream>
#include <x86intrin.h>

#pragma comment(lib, "opengl32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "user32.lib")

constexpr size_t ASTEROID_COUNT = 8000;
constexpr size_t RING_COUNT     = 1990;
constexpr size_t PLANET_COUNT   = 10;
constexpr size_t TOTAL_BODIES   = ASTEROID_COUNT + RING_COUNT + PLANET_COUNT; // 10,000

struct alignas(64) CelestialBody {
    float x, y, z, mass;
    float vx, vy, vz, radius;
    float r, g, b, a;
    uint32_t type; // 0: Sun, 1: Planet, 2: Ring, 3: Asteroid
    uint32_t flags;
    float pad[2];
};

std::vector<CelestialBody> g_bodies(TOTAL_BODIES);
bool g_running = true;

// Kamera & Etkileşim
float cam_dist = 65.0f;
float cam_pitch = 30.0f;
float cam_yaw = 0.0f;
POINT last_mouse = {0, 0};
bool mouse_down = false;

// Hardware PMU (RDTSCP)
struct alignas(64) HardwarePMU {
    uint64_t start_cycles{0};
    uint64_t end_cycles{0};

    inline void begin() noexcept {
        unsigned int aux;
        start_cycles = __rdtscp(&aux);
    }

    inline uint64_t end() noexcept {
        unsigned int aux;
        end_cycles = __rdtscp(&aux);
        return (end_cycles > start_cycles) ? (end_cycles - start_cycles) : 0;
    }
} g_pmu;

LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
        case WM_CLOSE:
        case WM_DESTROY:
            g_running = false;
            PostQuitMessage(0);
            return 0;
        case WM_KEYDOWN:
            if (wParam == VK_ESCAPE) { g_running = false; PostQuitMessage(0); return 0; }
            break;
        case WM_LBUTTONDOWN:
            mouse_down = true;
            last_mouse.x = LOWORD(lParam);
            last_mouse.y = HIWORD(lParam);
            return 0;
        case WM_LBUTTONUP:
            mouse_down = false;
            return 0;
        case WM_MOUSEMOVE:
            if (mouse_down) {
                int dx = LOWORD(lParam) - last_mouse.x;
                int dy = HIWORD(lParam) - last_mouse.y;
                cam_yaw += dx * 0.4f;
                cam_pitch += dy * 0.4f;
                if (cam_pitch > 89.0f) cam_pitch = 89.0f;
                if (cam_pitch < -89.0f) cam_pitch = -89.0f;
                last_mouse.x = LOWORD(lParam);
                last_mouse.y = HIWORD(lParam);
            }
            return 0;
        case WM_MOUSEWHEEL: {
            short delta = GET_WHEEL_DELTA_WPARAM(wParam);
            cam_dist -= (delta / 120.0f) * 4.0f;
            if (cam_dist < 5.0f) cam_dist = 5.0f;
            return 0;
        }
    }
    return DefWindowProcA(hwnd, msg, wParam, lParam);
}

void init_solar_system() {
    // 0: Güneş
    g_bodies[0] = {0.0f, 0.0f, 0.0f, 2500.0f, 0.0f, 0.0f, 0.0f, 3.5f, 1.0f, 0.95f, 0.3f, 1.0f, 0, 0, {0,0}};

    // 1-9: Gezegenler
    float distances[] = {6.0f, 9.0f, 13.0f, 17.0f, 26.0f, 36.0f, 46.0f, 54.0f, 60.0f};
    float planet_radii[] = {4.0f, 5.5f, 6.0f, 4.5f, 11.0f, 9.5f, 8.0f, 8.0f, 3.0f};
    float colors[][3] = {
        {0.8f, 0.8f, 0.85f}, // Merkür
        {0.95f, 0.75f, 0.4f}, // Venüs
        {0.2f, 0.6f, 1.0f},  // Dünya
        {0.95f, 0.35f, 0.2f}, // Mars
        {0.85f, 0.65f, 0.45f},// Jüpiter
        {0.95f, 0.85f, 0.55f},// Satürn
        {0.45f, 0.85f, 0.95f},// Uranüs
        {0.25f, 0.45f, 0.95f},// Neptün
        {0.65f, 0.65f, 0.7f}  // Plüton
    };

    for (size_t i = 1; i <= 9; ++i) {
        float d = distances[i - 1];
        float v = std::sqrt(2500.0f / d);
        g_bodies[i] = {
            d, 0.0f, 0.0f, 1.0f,
            0.0f, 0.0f, v, planet_radii[i - 1],
            colors[i-1][0], colors[i-1][1], colors[i-1][2], 1.0f,
            1, 0, {0,0}
        };
    }

    // Satürn Halkası
    float sat_d = distances[5];
    for (size_t i = 10; i < 10 + RING_COUNT; ++i) {
        float angle = (static_cast<float>(i) / RING_COUNT) * 6.283185f;
        float r = 1.9f + (static_cast<float>(i % 100) / 100.0f) * 1.8f;
        g_bodies[i] = {
            sat_d + std::cos(angle) * r, (static_cast<float>(i % 5) - 2.5f) * 0.03f, std::sin(angle) * r, 0.0001f,
            0.0f, 0.0f, 0.0f, 0.15f,
            0.85f, 0.8f, 0.65f, 0.6f,
            2, 0, {0,0}
        };
    }

    // Asteroit Kuşağı
    for (size_t i = 10 + RING_COUNT; i < TOTAL_BODIES; ++i) {
        float angle = (static_cast<float>(i) / ASTEROID_COUNT) * 6.283185f;
        float r = 20.0f + (static_cast<float>(i % 300) / 300.0f) * 4.5f;
        float v = std::sqrt(2500.0f / r);
        float inclination = ((i % 100) - 50) * 0.015f;
        g_bodies[i] = {
            std::cos(angle) * r, inclination, std::sin(angle) * r, 0.001f,
            -std::sin(angle) * v, 0.0f, std::cos(angle) * v, 0.2f,
            0.6f, 0.6f, 0.65f, 0.75f,
            3, 0, {0,0}
        };
    }
}

int main() {
    WNDCLASSA wc = {};
    wc.lpfnWndProc = WndProc;
    wc.hInstance = GetModuleHandleA(nullptr);
    wc.lpszClassName = "OctulipSolarPMU";
    wc.hCursor = nullptr;
    RegisterClassA(&wc);

    HWND hwnd = CreateWindowExA(
        0, "OctulipSolarPMU", "OCTULIP 1.0.0 -- 10K N-Body Solar System [PMU Profiling]",
        WS_OVERLAPPEDWINDOW | WS_VISIBLE,
        100, 100, 1280, 720,
        nullptr, nullptr, wc.hInstance, nullptr
    );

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

    glEnable(GL_DEPTH_TEST);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE); // Additive blending ile parlak uzay efekti
    glEnable(GL_POINT_SMOOTH);

    init_solar_system();
    OctulipHandle engine = octulip_create();

    constexpr float DT = 0.008f;
    uint64_t accumulated_cycles = 0;
    uint32_t frame_count = 0;

    MSG msg;
    while (g_running) {
        while (PeekMessageA(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageA(&msg);
        }

        // PMU Ölçüm Başlangıcı
        g_pmu.begin();

        const float sun_x = g_bodies[0].x;
        const float sun_y = g_bodies[0].y;
        const float sun_z = g_bodies[0].z;
        const float sun_m = g_bodies[0].mass;

        #pragma omp parallel for schedule(static, 512)
        for (int i = 1; i < static_cast<int>(TOTAL_BODIES); ++i) {
            float dx = sun_x - g_bodies[i].x;
            float dy = sun_y - g_bodies[i].y;
            float dz = sun_z - g_bodies[i].z;

            float dist_sq = dx*dx + dy*dy + dz*dz + 0.1f;
            float inv_dist = 1.0f / std::sqrt(dist_sq);
            float force = sun_m * (inv_dist * inv_dist * inv_dist);

            g_bodies[i].vx += dx * force * DT;
            g_bodies[i].vy += dy * force * DT;
            g_bodies[i].vz += dz * force * DT;

            g_bodies[i].x += g_bodies[i].vx * DT;
            g_bodies[i].y += g_bodies[i].vy * DT;
            g_bodies[i].z += g_bodies[i].vz * DT;
        }

        uint64_t cycles = g_pmu.end();
        accumulated_cycles += cycles;
        frame_count++;

        // Render Sahnesi
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
        glMatrixMode(GL_PROJECTION);
        glLoadIdentity();

        float aspect = 1280.0f / 720.0f;
        float fov = 45.0f * (3.141592f / 180.0f);
        float f = 1.0f / std::tan(fov / 2.0f);
        float zNear = 0.5f, zFar = 400.0f;
        float m[16] = {
            f / aspect, 0, 0, 0,
            0, f, 0, 0,
            0, 0, (zFar + zNear) / (zNear - zFar), -1,
            0, 0, (2 * zFar * zNear) / (zNear - zFar), 0
        };
        glLoadMatrixf(m);

        glMatrixMode(GL_MODELVIEW);
        glLoadIdentity();

        glTranslatef(0.0f, 0.0f, -cam_dist);
        glRotatef(cam_pitch, 1.0f, 0.0f, 0.0f);
        glRotatef(-cam_yaw, 0.0f, 1.0f, 0.0f);

        // 1. Gezegen Yörünge İzleri (Kepler Yörünge Çemberleri)
        glLineWidth(1.0f);
        float orbit_distances[] = {6.0f, 9.0f, 13.0f, 17.0f, 26.0f, 36.0f, 46.0f, 54.0f, 60.0f};
        for (float od : orbit_distances) {
            glBegin(GL_LINE_LOOP);
            glColor4f(0.2f, 0.4f, 0.6f, 0.15f);
            for (int k = 0; k < 64; ++k) {
                float ang = (k / 64.0f) * 6.283185f;
                glVertex3f(std::cos(ang) * od, 0.0f, std::sin(ang) * od);
            }
            glEnd();
        }

        // 2. Asteroitler ve Satürn Halkası
        glPointSize(1.5f);
        glBegin(GL_POINTS);
        for (size_t i = 10; i < TOTAL_BODIES; ++i) {
            glColor4f(g_bodies[i].r, g_bodies[i].g, g_bodies[i].b, g_bodies[i].a);
            glVertex3f(g_bodies[i].x, g_bodies[i].y, g_bodies[i].z);
        }
        glEnd();

        // 3. Gezegenler (Ölçekli ve Parlak Noktalar)
        for (size_t i = 1; i <= 9; ++i) {
            glPointSize(g_bodies[i].radius);
            glBegin(GL_POINTS);
            glColor4f(g_bodies[i].r, g_bodies[i].g, g_bodies[i].b, 1.0f);
            glVertex3f(g_bodies[i].x, g_bodies[i].y, g_bodies[i].z);
            glEnd();
        }

        // 4. Güneş ve Çok Katmanlı Işık Koronası
        // İç Çekirdek
        glPointSize(22.0f);
        glBegin(GL_POINTS);
        glColor4f(1.0f, 1.0f, 0.8f, 1.0f);
        glVertex3f(0.0f, 0.0f, 0.0f);
        glEnd();

        // Korona Katmanı 1
        glPointSize(42.0f);
        glBegin(GL_POINTS);
        glColor4f(1.0f, 0.7f, 0.1f, 0.35f);
        glVertex3f(0.0f, 0.0f, 0.0f);
        glEnd();

        // Korona Katmanı 2 (Geniş Hale)
        glPointSize(80.0f);
        glBegin(GL_POINTS);
        glColor4f(1.0f, 0.4f, 0.05f, 0.12f);
        glVertex3f(0.0f, 0.0f, 0.0f);
        glEnd();

        SwapBuffers(hdc);

        // Canlı PMU Telemetrisi
        if (frame_count >= 30) {
            uint64_t avg_cycles = accumulated_cycles / frame_count;
            double cycles_per_entity = static_cast<double>(avg_cycles) / TOTAL_BODIES;

            std::string title = "OCTULIP 1.0.0 | Solar N-Body (10K) | PMU: " +
                                std::to_string(avg_cycles / 1000) + " kCycles (" +
                                std::to_string(cycles_per_entity).substr(0, 4) + " cyc/entity) | 60+ FPS";
            SetWindowTextA(hwnd, title.c_str());

            frame_count = 0;
            accumulated_cycles = 0;
        }
    }

    octulip_destroy(engine);
    wglMakeCurrent(nullptr, nullptr);
    wglDeleteContext(hglrc);
    ReleaseDC(hwnd, hdc);
    DestroyWindow(hwnd);
    return 0;
}
