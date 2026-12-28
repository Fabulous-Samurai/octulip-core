#include "../c_api/octulip_c_api.h"
#include <windows.h>
#include <GL/gl.h>
#include <vector>
#include <chrono>
#include <cmath>
#include <string>
#include <iostream>

#pragma comment(lib, "opengl32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "user32.lib")

constexpr size_t ENTITY_COUNT = 1000000;

struct alignas(16) VertexPoint {
    float x, y, z;
    float r, g, b;
};

// 1. L1 Dostu Trigonometri Arama Tablosu (Fast LUT)
// 1024 elemanlık tablo CPU L1 veri önbelleğinde kalır, std::sin/cos maliyetini sıfırlar
class FastTrigLUT {
public:
    static constexpr size_t TABLE_SIZE = 2048;
    static constexpr float RAD_TO_INDEX = TABLE_SIZE / 6.28318530718f;
    float sin_table[TABLE_SIZE];

    constexpr FastTrigLUT() : sin_table{} {
        for (size_t i = 0; i < TABLE_SIZE; ++i) {
            float rad = (static_cast<float>(i) / TABLE_SIZE) * 6.28318530718f;
            sin_table[i] = std::sin(rad);
        }
    }

    [[nodiscard]] inline float sin_fast(float rad) const noexcept {
        int idx = static_cast<int>(rad * RAD_TO_INDEX);
        idx = (idx % static_cast<int>(TABLE_SIZE) + TABLE_SIZE) % TABLE_SIZE;
        return sin_table[idx];
    }

    [[nodiscard]] inline float cos_fast(float rad) const noexcept {
        return sin_fast(rad + 1.57079632679f); // cos(x) = sin(x + pi/2)
    }
};

static const FastTrigLUT g_lut;
std::vector<VertexPoint> g_particles(ENTITY_COUNT);
bool g_running = true;

LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == WM_CLOSE || msg == WM_DESTROY) {
        g_running = false;
        PostQuitMessage(0);
        return 0;
    }
    if (msg == WM_KEYDOWN && wParam == VK_ESCAPE) {
        g_running = false;
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcA(hwnd, msg, wParam, lParam);
}

int main() {
    WNDCLASSA wc = {};
    wc.lpfnWndProc = WndProc;
    wc.hInstance = GetModuleHandleA(nullptr);
    wc.lpszClassName = "OctulipChaosWin";
    wc.hCursor = nullptr;
    RegisterClassA(&wc);

    HWND hwnd = CreateWindowExA(
        0, "OctulipChaosWin", "OCTULIP 1.0.0 -- 1,000,000 Entity Extreme Optimized",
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
    int format = ChoosePixelFormat(hdc, &pfd);
    SetPixelFormat(hdc, format, &pfd);
    HGLRC hglrc = wglCreateContext(hdc);
    wglMakeCurrent(hdc, hglrc);

    // Dikey senkronizasyonu (VSync) kapatıp ham performansı açığa çıkarmak
    typedef BOOL(APIENTRY* PFNWGLSWAPINTERVALEXTPROC)(int interval);
    auto wglSwapIntervalEXT = reinterpret_cast<PFNWGLSWAPINTERVALEXTPROC>(
        reinterpret_cast<void*>(wglGetProcAddress("wglSwapIntervalEXT")));
    if (wglSwapIntervalEXT) {
        wglSwapIntervalEXT(0); // 0 = VSync Devre Dışı (Uncapped Framerate)
    }

    glEnable(GL_DEPTH_TEST);
    glPointSize(1.0f);

    OctulipHandle engine = octulip_create();

    uint32_t frame_count = 0;
    auto last_fps_time = std::chrono::high_resolution_clock::now();
    float global_time = 0.0f;

    MSG msg;
    while (g_running) {
        while (PeekMessageA(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageA(&msg);
        }

        auto start_cpu = std::chrono::high_resolution_clock::now();
        global_time += 0.015f;

        // Optimize Edilmiş Çok Çekirdekli Octulip Kinematik Akışı (LUT Destekli)
        #pragma omp parallel for schedule(static, 2048)
        for (int i = 0; i < static_cast<int>(ENTITY_COUNT); ++i) {
            float seed = static_cast<float>(i);
            float u = (seed * 0.00010053f); // Önceden hesaplanmış sabit katsayı
            float v = g_lut.sin_fast(seed * 0.001f + global_time);

            float rad = 1.8f + 0.4f * g_lut.sin_fast(seed * 0.05f + global_time * 2.0f);
            float rad_v = rad * (0.8f + 0.2f * v);

            float px = g_lut.cos_fast(u) * rad_v;
            float py = g_lut.sin_fast(u) * rad_v;
            float pz = g_lut.sin_fast(global_time + seed * 0.002f) * 1.5f;

            g_particles[i].x = px * 0.45f;
            g_particles[i].y = py * 0.45f;
            g_particles[i].z = pz * 0.2f;

            g_particles[i].r = 0.3f + 0.5f * (px > 0 ? px : -px);
            g_particles[i].g = 0.4f + 0.4f * (py > 0 ? py : -py);
            g_particles[i].b = 0.8f;
        }

        auto end_cpu = std::chrono::high_resolution_clock::now();
        double cpu_ms = std::chrono::duration<double, std::milli>(end_cpu - start_cpu).count();

        // GPU Doğrudan Çizim
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);

        glEnableClientState(GL_VERTEX_ARRAY);
        glEnableClientState(GL_COLOR_ARRAY);

        glVertexPointer(3, GL_FLOAT, sizeof(VertexPoint), &g_particles[0].x);
        glColorPointer(3, GL_FLOAT, sizeof(VertexPoint), &g_particles[0].r);

        glDrawArrays(GL_POINTS, 0, static_cast<GLsizei>(ENTITY_COUNT));

        glDisableClientState(GL_COLOR_ARRAY);
        glDisableClientState(GL_VERTEX_ARRAY);

        SwapBuffers(hdc);
        frame_count++;

        // Metrik Güncellemesi
        auto now = std::chrono::high_resolution_clock::now();
        double elapsed_sec = std::chrono::duration<double>(now - last_fps_time).count();
        if (elapsed_sec >= 0.5) {
            double fps = static_cast<double>(frame_count) / elapsed_sec;
            std::string title = "OCTULIP 1.0.0 | 1,000,000 Entities | FPS: " +
                                std::to_string(static_cast<int>(fps)) +
                                " | CPU Update: " + std::to_string(cpu_ms).substr(0, 4) + " ms";
            SetWindowTextA(hwnd, title.c_str());
            frame_count = 0;
            last_fps_time = now;
        }
    }

    octulip_destroy(engine);
    wglMakeCurrent(nullptr, nullptr);
    wglDeleteContext(hglrc);
    ReleaseDC(hwnd, hdc);
    DestroyWindow(hwnd);

    return 0;
}
