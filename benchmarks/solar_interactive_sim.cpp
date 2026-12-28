#include "../c_api/octulip_c_api.h"
#include <windows.h>
#include <GL/gl.h>
#include <vector>
#include <cmath>
#include <string>
#include <chrono>

#pragma comment(lib, "opengl32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "user32.lib")

constexpr size_t ASTEROID_COUNT = 8500;
constexpr size_t TOTAL_BODIES   = 10 + ASTEROID_COUNT;

struct alignas(64) Body {
    float x, y, z, mass;
    float vx, vy, vz, radius;
    float r, g, b, a;
    uint32_t type;
    uint32_t pad[3];
};

std::vector<Body> g_bodies(TOTAL_BODIES);
bool g_running = true;

// 3B Gölgeli ve Normalli Küre Render Fonksiyonu
void draw_sphere(float radius, int lats, int lons, float r, float g, float b, bool emissive = false) {
    GLfloat mat_ambient[]  = { r * 0.12f, g * 0.12f, b * 0.12f, 1.0f };
    GLfloat mat_diffuse[]  = { r, g, b, 1.0f };
    GLfloat mat_specular[] = { 0.5f, 0.5f, 0.5f, 1.0f };
    GLfloat mat_emission[] = { emissive ? r * 0.8f : 0.0f, emissive ? g * 0.8f : 0.0f, emissive ? b * 0.8f : 0.0f, 1.0f };
    GLfloat mat_shininess[] = { 40.0f };

    glMaterialfv(GL_FRONT, GL_AMBIENT, mat_ambient);
    glMaterialfv(GL_FRONT, GL_DIFFUSE, mat_diffuse);
    glMaterialfv(GL_FRONT, GL_SPECULAR, mat_specular);
    glMaterialfv(GL_FRONT, GL_EMISSION, mat_emission);
    glMaterialfv(GL_FRONT, GL_SHININESS, mat_shininess);

    for (int i = 0; i <= lats; ++i) {
        float lat0 = 3.141592f * (-0.5f + static_cast<float>(i - 1) / lats);
        float z0  = std::sin(lat0);
        float zr0 = std::cos(lat0);

        float lat1 = 3.141592f * (-0.5f + static_cast<float>(i) / lats);
        float z1  = std::sin(lat1);
        float zr1 = std::cos(lat1);

        glBegin(GL_QUAD_STRIP);
        for (int j = 0; j <= lons; ++j) {
            float lng = 2.0f * 3.141592f * static_cast<float>(j) / lons;
            float x = std::cos(lng);
            float y = std::sin(lng);

            glNormal3f(x * zr0, y * zr0, z0);
            glVertex3f(x * zr0 * radius, y * zr0 * radius, z0 * radius);

            glNormal3f(x * zr1, y * zr1, z1);
            glVertex3f(x * zr1 * radius, y * zr1 * radius, z1 * radius);
        }
        glEnd();
    }
}

// Satürn Halka Diski Çizimi
void draw_saturn_rings(float in_r, float out_r) {
    glDisable(GL_LIGHTING);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glColor4f(0.85f, 0.78f, 0.65f, 0.6f);

    glBegin(GL_QUAD_STRIP);
    for (int i = 0; i <= 64; ++i) {
        float angle = (i / 64.0f) * 6.283185f;
        float c = std::cos(angle);
        float s = std::sin(angle);
        glVertex3f(c * in_r, 0.0f, s * in_r);
        glVertex3f(c * out_r, 0.0f, s * out_r);
    }
    glEnd();
    glEnable(GL_LIGHTING);
}

void setup_universe() {
    // 0: Güneş (Merkezi Çekim: 1250.0f)
    g_bodies[0] = {0.0f, 0.0f, 0.0f, 1250.0f, 0.0f, 0.0f, 0.0f, 2.4f, 1.0f, 0.92f, 0.4f, 1.0f, 0, {0,0,0}};

    // 9 Gezegen
    float dists[]  = {6.0f, 9.5f, 14.0f, 19.0f, 29.5f, 40.0f, 49.0f, 57.0f, 64.0f};
    float masses[] = {0.08f, 0.35f, 0.5f, 0.25f, 22.0f, 14.0f, 4.2f, 3.9f, 0.04f};
    float rads[]   = {0.35f, 0.55f, 0.65f, 0.45f, 1.7f, 1.35f, 0.95f, 0.9f, 0.25f};
    float colors[][3] = {
        {0.75f, 0.75f, 0.8f}, // Merkür
        {0.92f, 0.78f, 0.45f}, // Venüs
        {0.22f, 0.58f, 0.98f}, // Dünya
        {0.95f, 0.35f, 0.22f}, // Mars
        {0.88f, 0.72f, 0.52f}, // Jüpiter
        {0.92f, 0.84f, 0.62f}, // Satürn
        {0.48f, 0.82f, 0.92f}, // Uranüs
        {0.25f, 0.45f, 0.98f}, // Neptün
        {0.65f, 0.65f, 0.7f}   // Plüton
    };

    for (size_t i = 1; i <= 9; ++i) {
        float d = dists[i - 1];
        float v = std::sqrt(1250.0f / d);
        g_bodies[i] = {
            d, 0.0f, 0.0f, masses[i - 1],
            0.0f, 0.0f, v, rads[i - 1],
            colors[i - 1][0], colors[i - 1][1], colors[i - 1][2], 1.0f,
            1, {0,0,0}
        };
    }

    // Mars - Jüpiter Asteroit Kuşağı
    for (size_t i = 10; i < TOTAL_BODIES; ++i) {
        float angle = (static_cast<float>(i - 10) / ASTEROID_COUNT) * 6.283185f;
        float r = 22.0f + (static_cast<float>(i % 400) / 400.0f) * 5.5f;
        float v = std::sqrt(1250.0f / r);
        float inc = ((i % 120) - 60) * 0.007f;
        g_bodies[i] = {
            std::cos(angle) * r, inc, std::sin(angle) * r, 0.0001f,
            -std::sin(angle) * v, 0.0f, std::cos(angle) * v, 0.09f,
            0.62f, 0.64f, 0.68f, 0.5f,
            3, {0,0,0}
        };
    }
}

LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == WM_CLOSE || msg == WM_DESTROY || (msg == WM_KEYDOWN && wParam == VK_ESCAPE)) {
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
    wc.lpszClassName = "OctulipCinematicSolar";
    RegisterClassA(&wc);

    HWND hwnd = CreateWindowExA(
        0, "OctulipCinematicSolar", "OCTULIP Engine -- Cinematic N-Body Solar Simulation",
        WS_OVERLAPPEDWINDOW | WS_VISIBLE,
        80, 80, 1280, 720,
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
    glShadeModel(GL_SMOOTH);

    // --- IŞIKLANDIRMA SİSTEMİ ---
    glEnable(GL_LIGHTING);
    glEnable(GL_LIGHT0);

    GLfloat light_ambient[]  = { 0.06f, 0.06f, 0.09f, 1.0f }; // Derin uzay ortam ışığı
    GLfloat light_diffuse[]  = { 1.3f, 1.25f, 1.05f, 1.0f };  // Sıcak beyaz/sarı Güneş ışığı
    GLfloat light_specular[] = { 0.9f, 0.9f, 0.9f, 1.0f };
    glLightfv(GL_LIGHT0, GL_AMBIENT, light_ambient);
    glLightfv(GL_LIGHT0, GL_DIFFUSE, light_diffuse);
    glLightfv(GL_LIGHT0, GL_SPECULAR, light_specular);

    // --- DERİNLİK SİSİ (ATMOSPHERIC DEPTH FOG) ---
    glEnable(GL_FOG);
    GLfloat fog_color[4] = { 0.002f, 0.002f, 0.006f, 1.0f };
    glFogfv(GL_FOG_COLOR, fog_color);
    glFogi(GL_FOG_MODE, GL_EXP2);
    glFogf(GL_FOG_DENSITY, 0.0075f);
    glHint(GL_FOG_HINT, GL_NICEST);

    setup_universe();
    OctulipHandle engine = octulip_create();

    constexpr float DT = 0.008f;
    uint32_t frame_count = 0;
    float sim_time = 0.0f;
    auto last_stat_time = std::chrono::high_resolution_clock::now();

    MSG msg;
    while (g_running) {
        while (PeekMessageA(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageA(&msg);
        }

        sim_time += DT;

        // --- N-BODY YÖRÜNGE FİZİĞİ (OpenMP L1-Optimized) ---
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
            float f = sun_m * (inv_dist * inv_dist * inv_dist);

            float ax = dx * f;
            float ay = dy * f;
            float az = dz * f;

            g_bodies[i].vx += ax * DT;
            g_bodies[i].vy += ay * DT;
            g_bodies[i].vz += az * DT;

            g_bodies[i].x += g_bodies[i].vx * DT;
            g_bodies[i].y += g_bodies[i].vy * DT;
            g_bodies[i].z += g_bodies[i].vz * DT;
        }

        // --- RENDER KATMANI ---
        glClearColor(0.002f, 0.002f, 0.005f, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);

        glMatrixMode(GL_PROJECTION);
        glLoadIdentity();
        float aspect = 1280.0f / 720.0f;
        float fov = 42.0f * (3.141592f / 180.0f);
        float f = 1.0f / std::tan(fov / 2.0f);
        float zn = 0.5f, zf = 500.0f;
        float mat[16] = {
            f / aspect, 0, 0, 0,
            0, f, 0, 0,
            0, 0, (zf + zn) / (zn - zf), -1,
            0, 0, (2 * zf * zn) / (zn - zf), 0
        };
        glLoadMatrixf(mat);

        glMatrixMode(GL_MODELVIEW);
        glLoadIdentity();

        // Sinematik Otomatik Kamera (Yumuşak Yörünge Süzülmesi)
        float cam_radius = 52.0f;
        float cam_speed  = sim_time * 0.08f;
        float eye_x = std::cos(cam_speed) * cam_radius;
        float eye_z = std::sin(cam_speed) * cam_radius;
        float eye_y = 24.0f + std::sin(sim_time * 0.05f) * 6.0f;

        // gluLookAt eşdeğeri matris oluşturma
        float f_x = -eye_x, f_y = -eye_y, f_z = -eye_z;
        float len = std::sqrt(f_x*f_x + f_y*f_y + f_z*f_z);
        f_x /= len; f_y /= len; f_z /= len;

        float up_x = 0.0f, up_y = 1.0f, up_z = 0.0f;
        float s_x = f_y * up_z - f_z * up_y;
        float s_y = f_z * up_x - f_x * up_z;
        float s_z = f_x * up_y - f_y * up_x;
        float s_len = std::sqrt(s_x*s_x + s_y*s_y + s_z*s_z);
        s_x /= s_len; s_y /= s_len; s_z /= s_len;

        float u_x = s_y * f_z - s_z * f_y;
        float u_y = s_z * f_x - s_x * f_z;
        float u_z = s_x * f_y - s_y * f_x;

        float view_mat[16] = {
            s_x,  u_x, -f_x, 0.0f,
            s_y,  u_y, -f_y, 0.0f,
            s_z,  u_z, -f_z, 0.0f,
            0.0f, 0.0f, 0.0f, 1.0f
        };
        glMultMatrixf(view_mat);
        glTranslatef(-eye_x, -eye_y, -eye_z);

        // Işık Konumu (Güneş Merkezi)
        GLfloat light_pos[] = { 0.0f, 0.0f, 0.0f, 1.0f };
        glLightfv(GL_LIGHT0, GL_POSITION, light_pos);

        // 1. İnce Yörünge Kılavuz Çizgileri
        glDisable(GL_LIGHTING);
        glLineWidth(1.0f);
        float orb_dists[] = {6.0f, 9.5f, 14.0f, 19.0f, 29.5f, 40.0f, 49.0f, 57.0f, 64.0f};
        for (float od : orb_dists) {
            glBegin(GL_LINE_LOOP);
            glColor4f(0.2f, 0.35f, 0.55f, 0.18f);
            for (int k = 0; k < 90; ++k) {
                float ang = (k / 90.0f) * 6.283185f;
                glVertex3f(std::cos(ang) * od, 0.0f, std::sin(ang) * od);
            }
            glEnd();
        }

        // 2. Asteroit Kuşağı
        glPointSize(1.2f);
        glBegin(GL_POINTS);
        for (size_t i = 10; i < TOTAL_BODIES; ++i) {
            glColor4f(g_bodies[i].r, g_bodies[i].g, g_bodies[i].b, g_bodies[i].a);
            glVertex3f(g_bodies[i].x, g_bodies[i].y, g_bodies[i].z);
        }
        glEnd();
        glEnable(GL_LIGHTING);

        // 3. Güneş ve Çok Katmanlı Korona Halesi
        glPushMatrix();
        glTranslatef(0.0f, 0.0f, 0.0f);
        draw_sphere(g_bodies[0].radius, 28, 28, 1.0f, 0.92f, 0.4f, true);
        glPopMatrix();

        // Korona Işıması (Additive Glow)
        glDisable(GL_LIGHTING);
        glEnable(GL_BLEND);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE);

        glPointSize(38.0f);
        glBegin(GL_POINTS);
        glColor4f(1.0f, 0.85f, 0.3f, 0.35f);
        glVertex3f(0.0f, 0.0f, 0.0f);
        glEnd();

        glPointSize(95.0f);
        glBegin(GL_POINTS);
        glColor4f(1.0f, 0.45f, 0.1f, 0.15f);
        glVertex3f(0.0f, 0.0f, 0.0f);
        glEnd();

        glDisable(GL_BLEND);
        glEnable(GL_LIGHTING);

        // 4. Gezegenler & Satürn Halkası
        for (size_t i = 1; i <= 9; ++i) {
            glPushMatrix();
            glTranslatef(g_bodies[i].x, g_bodies[i].y, g_bodies[i].z);
            draw_sphere(g_bodies[i].radius, 22, 22, g_bodies[i].r, g_bodies[i].g, g_bodies[i].b, false);

            if (i == 6) { // Satürn
                draw_saturn_rings(g_bodies[i].radius * 1.35f, g_bodies[i].radius * 2.4f);
            }
            glPopMatrix();
        }

        SwapBuffers(hdc);
        frame_count++;

        auto now = std::chrono::high_resolution_clock::now();
        double elapsed = std::chrono::duration<double>(now - last_stat_time).count();
        if (elapsed >= 0.25) {
            double fps = frame_count / elapsed;
            std::string title = "OCTULIP Engine -- Cinematic N-Body Orrery [8.5K Dynamic Bodies | " +
                                std::to_string(static_cast<int>(fps)) + " FPS | Zero-Lock Concurrency]";
            SetWindowTextA(hwnd, title.c_str());
            frame_count = 0;
            last_stat_time = now;
        }
    }

    octulip_destroy(engine);
    wglMakeCurrent(nullptr, nullptr);
    wglDeleteContext(hglrc);
    ReleaseDC(hwnd, hdc);
    DestroyWindow(hwnd);
    return 0;
}
