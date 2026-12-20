// Framini splash emblem: a photo card slides in and straightens inside a lime frame, with playlist dots and a spark.

#include "splash_emblem.h"

#include <math.h>

namespace {

constexpr uint32_t kSlate = 0x132433;
constexpr uint32_t kEdge = 0x25425C;
constexpr uint32_t kLime = 0xD5FF3F;
constexpr uint32_t kWhite = 0xFFFFFF;
constexpr float kPi = 3.14159265358979f;

enum : uint8_t { kFrame, kCard, kSun, kHorizon, kDot0, kDot1, kDot2, kSpark, kCount };

const HandeSplashPart kParts[] = {
    //      w   h   fill     fill_opa        border  bw  radius                  parent    pivot
    {       60, 52, 0x000000, 0,              kLime,  2,  8,                      -1,       HandeSplashPivot::Center},
    {       44, 36, kSlate,   LV_OPA_COVER,   kEdge,  1,  4,                      -1,       HandeSplashPivot::Center},
    {        8,  8, kLime,    LV_OPA_COVER,   0,      0,  HANDE_SPLASH_CIRCLE,    kCard,    HandeSplashPivot::Center},
    {       24,  3, kLime,    LV_OPA_COVER,   0,      0,  2,                      kCard,    HandeSplashPivot::Center},
    {        4,  4, kLime,    LV_OPA_COVER,   0,      0,  HANDE_SPLASH_CIRCLE,    -1,       HandeSplashPivot::Center},
    {        4,  4, kLime,    LV_OPA_COVER,   0,      0,  HANDE_SPLASH_CIRCLE,    -1,       HandeSplashPivot::Center},
    {        4,  4, kLime,    LV_OPA_COVER,   0,      0,  HANDE_SPLASH_CIRCLE,    -1,       HandeSplashPivot::Center},
    {        6,  6, kWhite,   LV_OPA_COVER,   0,      0,  HANDE_SPLASH_CIRCLE,    -1,       HandeSplashPivot::Center},
};

static inline float clamp01(float v) {
    return v < 0.f ? 0.f : (v > 1.f ? 1.f : v);
}

static inline float easeOutCubic(float v) {
    const float f = 1.f - clamp01(v);
    return 1.f - f * f * f;
}

static inline float easeOutBack(float v) {
    constexpr float c1 = 1.70158f;
    const float f = clamp01(v) - 1.f;
    return 1.f + (c1 + 1.f) * f * f * f + c1 * f * f;
}

static inline float q(float t, float a, float b, bool back = false) {
    if (back) return easeOutBack((t - a) / (b - a));
    return easeOutCubic((t - a) / (b - a));
}

static inline float lerp(float a, float b, float t) {
    return a + (b - a) * t;
}

static inline float pulse(float t, float start, float duration) {
    return sinf(kPi * clamp01((t - start) / duration));
}

static inline void appear(HandeSplashPose& p, float x, float y, float t, float a, float b,
                          bool back = true) {
    p.x = x;
    p.y = y;
    p.sx = p.sy = q(t, a, b, back);
    p.opa = clamp01((t - a) / fminf(180.f, b - a));
}

static inline void withSlide(HandeSplashPose& p, float sx, float sy, float ex, float ey,
                             float t, float a, float b, float rot0 = 0.f, float rot1 = 0.f) {
    const float f = q(t, a, b);
    p.x = lerp(sx, ex, f);
    p.y = lerp(sy, ey, f);
    p.sx = p.sy = 1.f;
    p.opa = clamp01((t - a) / 250.f);
    p.rot = lerp(rot0, rot1, f);
}

static void pose(uint32_t t_ms, HandeSplashPose* p) {
    const float t = static_cast<float>(t_ms);

    appear(p[kFrame], 0.f, 0.f, t, 0.f, 450.f);
    withSlide(p[kCard], -56.f, -6.f, 0.f, 0.f, t, 120.f, 820.f, -18.f, 0.f);

    p[kSun].x = -10.f;
    p[kSun].y = -6.f;
    p[kHorizon].x = 0.f;
    p[kHorizon].y = 10.f;

    for (int i = 0; i < 3; ++i) {
        const float a = 480.f + 80.f * i;
        const float f = q(t, a, a + 420.f);
        HandeSplashPose& dot = p[kDot0 + i];
        dot.x = -8.f + 8.f * i;
        dot.y = lerp(44.f, 34.f, f);
        dot.opa = f;
    }

    appear(p[kSpark], 26.f, -22.f, t, 800.f, 1100.f);
}

static void hold(uint32_t h_ms, HandeSplashPose* p) {
    const float h = static_cast<float>(h_ms);
    const float n = pulse(h, 400.f, 300.f);

    p[kCard].x = -6.f * n + 6.f * pulse(h, 700.f, 300.f);
    p[kCard].opa = 1.f - 0.3f * n;
    p[kDot0].opa = h < 650.f ? 1.f : 0.5f;
    const float dot1Scale = h < 650.f ? 1.f : 1.4f;
    p[kDot1].sx = dot1Scale;
    p[kDot1].sy = dot1Scale;
}

}  // namespace

const HandeSplashEmblem kSplashEmblem = {kParts, kCount, pose, hold};
