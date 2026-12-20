#include <nds.h>
#include <filesystem.h>
#include <fat.h>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include "ms_assets.h"

static constexpr int SCR_W = 256;
static constexpr int SCR_H = 192;
static constexpr float GROUND_Y = 160.0f;
static constexpr float WORLD_W  = 1860.0f;
static constexpr float BOSS_CAM_X = WORLD_W - (float)SCR_W;

// Bottom Screen (Sub 2D Engine on VRAM_C) framebuffer
static u16 fbSub[SCR_W * SCR_H];

// Fast deterministic RNG & trig
static uint32_t gRng = 0x51A7BEEFu;
static inline uint32_t rnd32() {
    uint32_t x = gRng;
    x ^= x << 13; x ^= x >> 17; x ^= x << 5;
    gRng = x;
    return x;
}
static inline int rndInt(int n) { return (n > 0) ? (int)(rnd32() % (uint32_t)n) : 0; }
static inline float rndF() { return (float)(rnd32() & 0xFFFFu) / 65535.0f; }

static float gSinLut[256];
static void initTrig() {
    for (int i = 0; i < 256; ++i) gSinLut[i] = sinf((float)i * (6.2831853f / 256.0f));
}
static inline float fastSin(float r) { return gSinLut[((int)(r * 40.743665f)) & 255]; }
static inline float fastCos(float r) { return gSinLut[(((int)(r * 40.743665f)) + 64) & 255]; }
static inline float clampf(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }
static inline int clampi(int v, int lo, int hi) { return v < lo ? lo : (v > hi ? hi : v); }

static inline u16 col15(int r, int g, int b) {
    if (r < 0) r = 0; else if (r > 31) r = 31;
    if (g < 0) g = 0; else if (g > 31) g = 31;
    if (b < 0) b = 0; else if (b > 31) b = 31;
    return (u16)(BIT(15) | r | (g << 5) | (b << 10));
}
static inline u16 rgb8(int r, int g, int b) { return col15(r >> 3, g >> 3, b >> 3); }

static inline void putPx(u16* fb, int x, int y, u16 c) {
    if ((unsigned)x < SCR_W && (unsigned)y < SCR_H) fb[y * SCR_W + x] = c;
}
static void fillRect(u16* fb, int x, int y, int w, int h, u16 c) {
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > SCR_W) w = SCR_W - x;
    if (y + h > SCR_H) h = SCR_H - y;
    if (w <= 0 || h <= 0) return;
    for (int j = y; j < y + h; ++j) {
        u16* row = fb + j * SCR_W + x;
        for (int i = 0; i < w; ++i) row[i] = c;
    }
}
static void drawRect(u16* fb, int x, int y, int w, int h, u16 c) {
    fillRect(fb, x, y, w, 1, c);
    fillRect(fb, x, y + h - 1, w, 1, c);
    fillRect(fb, x, y, 1, h, c);
    fillRect(fb, x + w - 1, y, 1, h, c);
}

// Compact crisp 3x5 arcade bitmap font
struct Glyph { char ch; uint16_t bits; };
static const Glyph FONT_TABLE[] = {
    {'0',0x7B6F},{'1',0x2497},{'2',0x73E7},{'3',0x73CF},{'4',0x5BC9},
    {'5',0x79CF},{'6',0x79EF},{'7',0x7249},{'8',0x7BEF},{'9',0x7BCF},
    {'A',0x2B6D},{'B',0x6BEB},{'C',0x7247},{'D',0x6B6E},{'E',0x79E7},
    {'F',0x79E4},{'G',0x72EF},{'H',0x5BED},{'I',0x7497},{'J',0x124E},
    {'K',0x5AED},{'L',0x4927},{'M',0x5F6D},{'N',0x6B6D},{'O',0x7B6F},
    {'P',0x7BE4},{'Q',0x7B7F},{'R',0x7AED},{'S',0x79CE},{'T',0x7492},
    {'U',0x5B6F},{'V',0x5B6A},{'W',0x5B7D},{'X',0x5AAD},{'Y',0x5AA2},
    {'Z',0x72A7},{'-',0x01C0},{'+',0x05D0},{':',0x0410},{'!',0x2492},
    {'%',0x52A5},{'/',0x12A4},{'.',0x0002},{',',0x0014},{'(',0x2491},
    {')',0x4492},{'[',0x6493},{']',0x6497},{'<',0x1511},{'>',0x4454},
    {' ',0x0000}
};
static constexpr int FONT_COUNT = (int)(sizeof(FONT_TABLE) / sizeof(FONT_TABLE[0]));
static int glyphIndexOf(char c) {
    if (c >= 'a' && c <= 'z') c = (char)(c - 'a' + 'A');
    for (int i = 0; i < FONT_COUNT; ++i) if (FONT_TABLE[i].ch == c) return i;
    return FONT_COUNT - 1;
}
static void drawTextSub(int x, int y, const char* s, u16 c, int scale = 1) {
    int cx = x;
    while (*s) {
        uint16_t b = FONT_TABLE[glyphIndexOf(*s++)].bits;
        for (int r = 0; r < 5; ++r) {
            for (int col = 0; col < 3; ++col) {
                if (b & (1u << (14 - (r * 3 + col)))) {
                    if (scale == 1) putPx(fbSub, cx + col, y + r, c);
                    else fillRect(fbSub, cx + col * scale, y + r * scale, scale, scale, c);
                }
            }
        }
        cx += 4 * scale;
    }
}

// =========================================================================
// NITROFS GPU TEXTURE ENGINE (256x128 ILLUSTRATED BGS + 200 GL_RGB16 SPRITES)
// =========================================================================
struct GfxEntry {
    uint32_t texOff;
    uint32_t palOff;
    uint16_t w, h;
    uint8_t  fmt, szX, szY, aspect16;
};
struct SfxEntry { uint32_t offset, len; uint16_t rate, flags; };

static FILE* gGfxFile = nullptr;
static GfxEntry gGfxTable[GFX_COUNT + 4];
static uint32_t gGfxCount = 0;
static int gTexHandle[GFX_COUNT + 4];
static uint32_t gUsedTexBytes = 0, gUsedPalBytes = 0;
static int gFontTexId = -1;
alignas(4) static uint8_t gTexStage[32768]; // Supports full 256x128 RGB256 illustrated panoramas!
alignas(4) static u16     gPalStage[256];

static FILE* gSfxFile = nullptr;
static SfxEntry gSfxTable[SFX_COUNT + 4];
static uint32_t gSfxCount = 0;
static bool gAudioOn = true;
static int8_t*  gSfxRam[SFX_COUNT];
static uint32_t gSfxLen[SFX_COUNT];
static uint16_t gSfxRate[SFX_COUNT];
static int8_t   gBgmBuf[112000];
static int      gBgmCh = -1;
static SfxId    gCurBgm = SFX_NONE;

static void uploadFontAtlas() {
    std::memset(gTexStage, 0, 64 * 64);
    std::memset(gPalStage, 0, 64);
    gPalStage[0] = 0;
    gPalStage[1] = rgb8(255, 255, 255);
    for (int gi = 0; gi < FONT_COUNT && gi < 64; ++gi) {
        int gx = (gi & 7) * 8, gy = (gi >> 3) * 8;
        uint16_t bits = FONT_TABLE[gi].bits;
        for (int r = 0; r < 5; ++r)
            for (int c = 0; c < 3; ++c)
                if (bits & (1u << (14 - (r * 3 + c))))
                    gTexStage[(gy + 1 + r) * 64 + (gx + 2 + c)] = 0xE1u;
    }
    DC_FlushRange(gTexStage, 4096);
    DC_FlushRange(gPalStage, 64);
    int tid = -1;
    glGenTextures(1, &tid);
    if (tid >= 0) {
        glBindTexture(0, tid);
        glTexImage2D(0, 0, GL_RGB32_A3, TEXTURE_SIZE_64, TEXTURE_SIZE_64, 0, TEXGEN_TEXCOORD, gTexStage);
        glColorTableEXT(0, 0, 32, 0, 0, gPalStage);
        gFontTexId = tid;
        gUsedTexBytes += 4096;
        gUsedPalBytes += 64;
    }
}

static int ensureTex(GfxId id, bool repeatWrap = false) {
    if (id < 0 || (uint32_t)id >= gGfxCount || !gGfxFile) return -1;
    if (gTexHandle[id] >= 0) return gTexHandle[id];
    const GfxEntry& e = gGfxTable[id];
    uint32_t tsz   = (e.fmt == 3) ? (((uint32_t)e.w * (uint32_t)e.h) >> 1) : ((uint32_t)e.w * (uint32_t)e.h);
    uint32_t pcols = (e.fmt == 3) ? 16u : ((e.fmt == 2) ? 32u : 256u);
    uint32_t psz   = pcols * 2u;
    if (tsz == 0 || tsz > sizeof(gTexStage)) return -1;
    if (gUsedTexBytes + tsz > 380u * 1024u || gUsedPalBytes + psz > 62u * 1024u) return -1;

    std::fseek(gGfxFile, (long)e.texOff, SEEK_SET);
    if (std::fread(gTexStage, 1, tsz, gGfxFile) != tsz) return -1;
    std::fseek(gGfxFile, (long)e.palOff, SEEK_SET);
    if (std::fread(gPalStage, 1, psz, gGfxFile) != psz) return -1;
    DC_FlushRange(gTexStage, tsz);
    DC_FlushRange(gPalStage, psz);

    int tid = -1;
    glGenTextures(1, &tid);
    if (tid < 0) return -1;
    GL_TEXTURE_TYPE_ENUM glFmt = (e.fmt == 3) ? GL_RGB16 : ((e.fmt == 2) ? GL_RGB32_A3 : GL_RGB256);
    int params = TEXGEN_TEXCOORD;
    if (repeatWrap) params |= GL_TEXTURE_WRAP_S | GL_TEXTURE_WRAP_T;
    if (e.fmt == 1 || e.fmt == 3) params |= GL_TEXTURE_COLOR0_TRANSPARENT;
    glBindTexture(0, tid);
    if (!glTexImage2D(0, 0, glFmt, e.szX, e.szY, 0, params, gTexStage)) return -1;
    glColorTableEXT(0, 0, (u16)pcols, 0, 0, gPalStage);
    gTexHandle[id] = tid;
    gUsedTexBytes += tsz;
    gUsedPalBytes += psz;
    return tid;
}

static void initNitroAssets() {
    for (int i = 0; i < GFX_COUNT + 4; ++i) gTexHandle[i] = -1;
    for (int i = 0; i < SFX_COUNT; ++i) { gSfxRam[i] = nullptr; gSfxLen[i] = 0; gSfxRate[i] = 11025; }
    if (!nitroFSInit(NULL)) return;

    gGfxFile = std::fopen("nitro:/ms_gfx.pak", "rb");
    if (gGfxFile) {
        char mag[4]; uint32_t cnt = 0;
        if (std::fread(mag, 1, 4, gGfxFile) == 4 && std::memcmp(mag, "MS3D", 4) == 0 &&
            std::fread(&cnt, 1, 4, gGfxFile) == 4) {
            if (cnt > GFX_COUNT) cnt = GFX_COUNT;
            if (std::fread(gGfxTable, sizeof(GfxEntry), cnt, gGfxFile) == cnt) gGfxCount = cnt;
        }
    }

    gSfxFile = std::fopen("nitro:/ms_sfx.pak", "rb");
    if (gSfxFile) {
        char mag[4]; uint32_t cnt = 0;
        if (std::fread(mag, 1, 4, gSfxFile) == 4 && std::memcmp(mag, "MSSX", 4) == 0 &&
            std::fread(&cnt, 1, 4, gSfxFile) == 4) {
            if (cnt > SFX_COUNT) cnt = SFX_COUNT;
            if (std::fread(gSfxTable, sizeof(SfxEntry), cnt, gSfxFile) == cnt) {
                gSfxCount = cnt;
                for (uint32_t i = 0; i < gSfxCount; ++i) {
                    if (i == (uint32_t)SFX_BGM_MISSION || i == (uint32_t)SFX_BGM_BOSS) continue;
                    uint32_t ln = gSfxTable[i].len & ~3u;
                    if (ln >= 64 && ln <= 32768u) {
                        int8_t* b = (int8_t*)std::malloc(ln);
                        if (b) {
                            std::fseek(gSfxFile, (long)gSfxTable[i].offset, SEEK_SET);
                            if (std::fread(b, 1, ln, gSfxFile) == ln) {
                                DC_FlushRange(b, ln);
                                gSfxRam[i] = b;
                                gSfxLen[i] = ln;
                                gSfxRate[i] = gSfxTable[i].rate;
                            } else std::free(b);
                        }
                    }
                }
            }
        }
    }
}

static void playSfx(SfxId id, u8 vol = 104, u8 pan = 64) {
    if (!gAudioOn || id < 0 || id >= SFX_COUNT) return;
    if (gSfxRam[id] && gSfxLen[id] >= 64) {
        soundPlaySample(gSfxRam[id], SoundFormat_8Bit, gSfxLen[id], gSfxRate[id], vol, pan, false, 0);
    }
}

static void setBgm(SfxId want) {
    if (!gAudioOn) want = SFX_NONE;
    if (want == gCurBgm) return;
    if (gBgmCh >= 0) { soundKill(gBgmCh); gBgmCh = -1; }
    gCurBgm = want;
    if (want == SFX_NONE || !gSfxFile || (uint32_t)want >= gSfxCount) return;
    const SfxEntry& e = gSfxTable[want];
    uint32_t ln = e.len & ~3u;
    if (ln > sizeof(gBgmBuf)) ln = sizeof(gBgmBuf) & ~3u;
    if (ln < 64) return;
    std::fseek(gSfxFile, (long)e.offset, SEEK_SET);
    uint32_t got = (uint32_t)std::fread(gBgmBuf, 1, ln, gSfxFile) & ~3u;
    if (got >= 64) {
        DC_FlushRange(gBgmBuf, got);
        gBgmCh = soundPlaySample(gBgmBuf, SoundFormat_8Bit, got, e.rate, 58, 64, true, 0);
    }
}

// missionIdx = -1 for Main Menu (loads Title Logo); 0..2 for Missions 1..3 (loads ALL 200 sprites + mission BG + Boss!)
static void loadMissionVRAM(int missionIdx) {
    glResetTextures();
    for (int i = 0; i < GFX_COUNT + 4; ++i) gTexHandle[i] = -1;
    gUsedTexBytes = 0; gUsedPalBytes = 0; gFontTexId = -1;
    uploadFontAtlas();

    bool isMenu = (missionIdx < 0);
    int m = isMenu ? 0 : (missionIdx % 3);

    // 1. REAL Illustrated Nano Banana Panorama (256x128) + Seamless Ground (128x32)
    ensureTex((GfxId)(GFX_BG0_SKY + m * 2), true);
    ensureTex((GfxId)(GFX_BG0_GND + m * 2), true);

    if (isMenu) {
        ensureTex(GFX_LOGO_LEFT);
        ensureTex(GFX_LOGO_RIGHT);
        for (int id = GFX_HERO_RUN_0; id <= GFX_HERO_RUN_7; ++id) ensureTex((GfxId)id);
        for (int id = GFX_REBEL_PANIC_0; id <= GFX_REBEL_PANIC_3; ++id) ensureTex((GfxId)id);
        for (int id = GFX_SLUG_TANK_0; id <= GFX_SLUG_TANK_3; ++id) ensureTex((GfxId)id);
        ensureTex(GFX_SLUG_CAMEL);
        ensureTex(GFX_SLUG_FLYER);
        ensureTex(GFX_PART_ENV_PALM);
        return;
    }

    // 2. Hero (24f), ALL Rebels + 8 NEW Enemies (40f), Tank/Halftrack/8 NEW Vehicles+Slugs (24f),
    //    8 NEW Props+Critters (8f), POW (8f), Watchtower (8f), Bunker (8f)
    for (int id = GFX_HERO_RUN_0; id <= GFX_STRUCT_BUNKER_7; ++id) ensureTex((GfxId)id);

    // 3. Pickups (8f), Projectiles/VFX (8f), Explosions (8f), ALL 24 REAL Nano Banana Moving Parts!
    for (int id = GFX_PICK_H; id <= GFX_PART_ENV_RADAR; ++id) ensureTex((GfxId)id);

    // 4. Active Mission's Multi-Part Tactical Boss + Detachable Turrets/Pods!
    for (int id = GFX_BOSS0_TURRET_0; id <= GFX_BOSS0_POD_3; ++id) ensureTex((GfxId)id);
    if (m == 0) {
        for (int id = GFX_BOSS0_BODY_0; id <= GFX_BOSS0_BODY_7; ++id) ensureTex((GfxId)id);
    } else if (m == 1) {
        for (int id = GFX_BOSS1_BODY_0; id <= GFX_BOSS1_BODY_7; ++id) ensureTex((GfxId)id);
    } else {
        for (int id = GFX_BOSS2_BODY_0; id <= GFX_BOSS2_BODY_7; ++id) ensureTex((GfxId)id);
    }
}

// =========================================================================
// 3D ORTHOGRAPHIC 2D SPRITE RENDERER (60 FPS HARDWARE-ROTATED PARTS!)
// =========================================================================
static inline void drawQuadColor(float x, float y, float w, float h, u8 r, u8 g, u8 b, int alpha = 31, int pid = 20, float z = 1.0f) {
    glPolyFmt(POLY_ALPHA(alpha) | POLY_CULL_NONE | POLY_ID(pid));
    glBindTexture(0, 0);
    glColor3b(r, g, b);
    v16 x0 = floattov16(x * (1.0f / 64.0f));
    v16 y0 = floattov16(y * (1.0f / 64.0f));
    v16 x1 = floattov16((x + w) * (1.0f / 64.0f));
    v16 y1 = floattov16((y + h) * (1.0f / 64.0f));
    v16 vz = floattov16(z);
    glBegin(GL_QUADS);
    glVertex3v16(x0, y0, vz);
    glVertex3v16(x1, y0, vz);
    glVertex3v16(x1, y1, vz);
    glVertex3v16(x0, y1, vz);
    glEnd();
}

static inline void drawSprite(GfxId id, float x, float y, float w, float h,
                              bool flipX = false, u8 r = 255, u8 g = 255, u8 b = 255,
                              int alpha = 31, int pid = 10, float z = 1.0f,
                              float uScroll = 0.0f, float uRepeat = 1.0f) {
    int tid = (id >= 0 && (uint32_t)id < gGfxCount) ? gTexHandle[id] : -1;
    if (tid < 0) { drawQuadColor(x, y, w, h, r, g, b, alpha, pid, z); return; }
    const GfxEntry& e = gGfxTable[id];
    glPolyFmt(POLY_ALPHA(alpha) | POLY_CULL_NONE | POLY_ID(pid));
    glBindTexture(0, tid);
    glColor3b(r, g, b);

    float us = uScroll - floorf(uScroll);
    t16 u0 = floattot16(us * (float)e.w);
    t16 u1 = floattot16((us + uRepeat) * (float)e.w);
    t16 v0 = 0, v1 = inttot16(e.h);
    if (flipX) { t16 tmp = u0; u0 = u1; u1 = tmp; }

    v16 x0 = floattov16(x * (1.0f / 64.0f));
    v16 y0 = floattov16(y * (1.0f / 64.0f));
    v16 x1 = floattov16((x + w) * (1.0f / 64.0f));
    v16 y1 = floattov16((y + h) * (1.0f / 64.0f));
    v16 vz = floattov16(z);
    glBegin(GL_QUADS);
    glTexCoord2t16(u0, v0); glVertex3v16(x0, y0, vz);
    glTexCoord2t16(u1, v0); glVertex3v16(x1, y0, vz);
    glTexCoord2t16(u1, v1); glVertex3v16(x1, y1, vz);
    glTexCoord2t16(u0, v1); glVertex3v16(x0, y1, vz);
    glEnd();
}

static inline void drawSpriteRot(GfxId id, float cx, float cy, float w, float h, float rotDeg,
                                 bool flipX = false, u8 r = 255, u8 g = 255, u8 b = 255,
                                 int alpha = 31, int pid = 12, float z = 1.55f) {
    int tid = (id >= 0 && (uint32_t)id < gGfxCount) ? gTexHandle[id] : -1;
    if (tid < 0) return;
    const GfxEntry& e = gGfxTable[id];
    glPolyFmt(POLY_ALPHA(alpha) | POLY_CULL_NONE | POLY_ID(pid));
    glBindTexture(0, tid);
    glColor3b(r, g, b);

    t16 u0 = 0, v0 = 0, u1 = inttot16(e.w), v1 = inttot16(e.h);
    if (flipX) { t16 tmp = u0; u0 = u1; u1 = tmp; }
    v16 hw = floattov16(w * (0.5f / 64.0f));
    v16 hh = floattov16(h * (0.5f / 64.0f));

    glPushMatrix();
    glTranslatef(cx * (1.0f / 64.0f), cy * (1.0f / 64.0f), z);
    if (rotDeg != 0.0f) glRotatef(rotDeg, 0.0f, 0.0f, 1.0f);
    glBegin(GL_QUADS);
    glTexCoord2t16(u0, v0); glVertex3v16(-hw, -hh, 0);
    glTexCoord2t16(u1, v0); glVertex3v16( hw, -hh, 0);
    glTexCoord2t16(u1, v1); glVertex3v16( hw,  hh, 0);
    glTexCoord2t16(u0, v1); glVertex3v16(-hw,  hh, 0);
    glEnd();
    glPopMatrix(1);
}

static void drawTextTop(float px, float py, const char* s, u8 r, u8 g, u8 b, float scale = 1.0f, float z = 3.2f) {
    if (gFontTexId < 0 || !s) return;
    glPolyFmt(POLY_ALPHA(31) | POLY_CULL_NONE | POLY_ID(30));
    glBindTexture(0, gFontTexId);
    glColor3b(r, g, b);
    v16 vz = floattov16(z);
    float cx = px, cw = 8.0f * scale, ch = 8.0f * scale;
    glBegin(GL_QUADS);
    while (*s) {
        int gi = glyphIndexOf(*s++);
        int gx = (gi & 7) * 8, gy = (gi >> 3) * 8;
        t16 u0 = inttot16(gx), v0 = inttot16(gy), u1 = inttot16(gx + 8), v1 = inttot16(gy + 8);
        v16 x0 = floattov16((cx - 2.0f * scale) * (1.0f / 64.0f));
        v16 y0 = floattov16((py - 1.0f * scale) * (1.0f / 64.0f));
        v16 x1 = floattov16((cx - 2.0f * scale + cw) * (1.0f / 64.0f));
        v16 y1 = floattov16((py - 1.0f * scale + ch) * (1.0f / 64.0f));
        glTexCoord2t16(u0, v0); glVertex3v16(x0, y0, vz);
        glTexCoord2t16(u1, v0); glVertex3v16(x1, y0, vz);
        glTexCoord2t16(u1, v1); glVertex3v16(x1, y1, vz);
        glTexCoord2t16(u0, v1); glVertex3v16(x0, y1, vz);
        cx += 4.0f * scale;
    }
    glEnd();
}

// =========================================================================
// AUTOMATIC SD CARD SAVE DATA (fat:/MetalSlugDS.sav)
// =========================================================================
struct SaveData {
    uint32_t magic;
    int32_t  unlockedMission; // 1..3
    int32_t  bestScore;
    int32_t  totalPows;
    uint8_t  difficulty;      // 0=Easy, 1=Normal, 2=Hard
    uint8_t  audioOn;
    uint16_t pad;
};
static bool gFatOk = false;
static char gSavePath[256] = "fat:/MetalSlugDS.sav";
static SaveData gSave = { 0x4D534453u, 1, 0, 0, 1, 1, 0 };

static void initSave() {
    gFatOk = fatInitDefault();
    if (!gFatOk) return;
    char* cwd = fatGetDefaultCwd();
    const char* base = (cwd && cwd[0]) ? cwd : fatGetDefaultDrive();
    if (!base || !base[0]) base = "fat:/";
    size_t bl = std::strlen(base);
    std::snprintf(gSavePath, sizeof(gSavePath), (bl > 0 && base[bl - 1] == '/') ? "%sMetalSlugDS.sav" : "%s/MetalSlugDS.sav", base);
    if (cwd) std::free(cwd);

    FILE* f = std::fopen(gSavePath, "rb");
    if (f) {
        SaveData tmp;
        if (std::fread(&tmp, 1, sizeof(tmp), f) == sizeof(tmp) && tmp.magic == 0x4D534453u) {
            if (tmp.unlockedMission < 1) tmp.unlockedMission = 1;
            if (tmp.unlockedMission > 3) tmp.unlockedMission = 3;
            if (tmp.difficulty > 2) tmp.difficulty = 1;
            gSave = tmp;
            gAudioOn = (gSave.audioOn != 0);
        }
        std::fclose(f);
    }
}

static void writeSave() {
    gSave.audioOn = gAudioOn ? 1 : 0;
    if (!gFatOk) return;
    FILE* f = std::fopen(gSavePath, "wb");
    if (f) {
        std::fwrite(&gSave, 1, sizeof(gSave), f);
        std::fclose(f);
    }
}

// =========================================================================
// METAL SLUG GAMEPLAY ENGINE (200 REAL NANO BANANA SPRITES + 20 UNIT TYPES!)
// =========================================================================
enum GameState { ST_MENU = 0, ST_PLAYING, ST_PAUSE, ST_MISSION_CLEAR, ST_GAME_OVER, ST_ALL_CLEAR };
enum WeaponId  { WP_PISTOL = 0, WP_HMG, WP_SHOTGUN, WP_ROCKET, WP_FLAME };
enum EnemyKind {
    EK_RIFLE = 0, EK_BAZOOKA, EK_SHIELD, EK_VEHICLE,
    EK_GRENADIER, EK_FLAMER, EK_OFFICER, EK_SNIPER,
    EK_PARA, EK_JETPACK, EK_MORTAR, EK_FROGMAN,
    EK_CHOPPER, EK_JEEP, EK_BIPLANE, EK_DRONE,
    EK_HOWITZER, EK_BULLDOZER, EK_DOG, EK_MONKEY, EK_SPIDER
};
enum SlugType { SLUG_TANK = 0, SLUG_CAMEL = 1, SLUG_FLYER = 2 };

static const char* WEAPON_SHORT[5] = { "P", "H", "S", "R", "F" };
static const char* WEAPON_NAME[5]  = { "PISTOL", "HEAVY MACHINE GUN!", "SHOTGUN!", "ROCKET LAUNCHER!", "FLAME SHOT!" };
static const char* MISSION_NAME[3] = { "JUNGLE OUTPOST", "DESERT CONVOY", "STEEL FORTRESS" };
static const char* BOSS_NAME[3]    = { "IRON CRAB MK-IV", "DUNE JUGGERNAUT", "SKY VALKYRIE" };
static const char* SLUG_LABEL[3]   = { "SV-001 TANK", "CAMEL SLUG", "SLUG FLYER" };
static const char* DIFF_LABEL[3]   = { "EASY", "NORMAL", "HARD" };

static inline bool isAerialKind(EnemyKind k) {
    return k == EK_PARA || k == EK_JETPACK || k == EK_CHOPPER || k == EK_BIPLANE || k == EK_DRONE;
}
static inline bool isHeavyVehKind(EnemyKind k) {
    return k == EK_VEHICLE || k == EK_CHOPPER || k == EK_JEEP || k == EK_BIPLANE || k == EK_HOWITZER || k == EK_BULLDOZER;
}

struct Bullet {
    bool active, fromEnemy;
    int  kind; // 0=bullet, 1=rocket, 2=flame, 3=grenade/shell, 4=shotgun, 5=enemy_orb
    float x, y, vx, vy;
    int dmg, life;
    bool flip;
};

struct Enemy {
    bool active;
    EnemyKind kind;
    float x, y, vx, vy, baseY;
    int hp, maxHp, shootCd, animT, flashT;
    bool facingRight;
    bool spotted;
    int  gagKind;
    int  panicT, fireT, reloadT, blockT, deadT;
};

struct Structure {
    bool active;
    int  kind; // 0=Watchtower (8f), 1=Sandbag Bunker (8f)
    float x, y;
    int hp, maxHp, flashT, hitShakeT;
    int dropKind;
    bool dropped;
};

struct BattleProp {
    bool active;
    int  kind; // 0=Explosive Barrel, 1=Ammo Crates, 2=Tank Trap, 3=Radio Tower, 4=Ambient Desert Camel
    float x, y;
    int hp, flashT;
};

struct Pow {
    bool active, freed;
    float x, y;
    int freeT, dropKind;
    bool dropped;
};

struct Pickup {
    bool active;
    int kind; // 0=H, 1=S, 2=R, 3=F, 4=Grenades, 5=Medkit, 6=Roast Turkey, 7=Gold Chest
    float x, y, vy;
    int life;
};

struct Explosion {
    bool active;
    float x, y, size;
    int frame, tick;
    bool isSpark;
};

struct MovingProp {
    bool  active;
    int   kind; // 0=shell, 1=smoke_ring, 2=coffee_mug, 3=wood, 4=gear, 5=general_chute
    float x, y, vx, vy, rot, vrot, size;
    int   life, maxLife;
};

struct SlugVehicle {
    bool active, occupied;
    SlugType type;
    float x, y, vy;
    int hp, maxHp, flashT, cannonCd, fireCd, animT;
    int chargeT, recoilT, landT;
    bool facingRight;
};

struct BossPart {
    bool alive;
    float offX, offY, w, h;
    int hp, maxHp, flashT, shootCd;
    int fireT;
};

struct TacticalBoss {
    bool active, triggered, defeated;
    float x, y, baseY;
    float phaseT;
    int defeatBoomT;
    BossPart parts[3];
};

static constexpr int MAX_BULLETS = 52;
static constexpr int MAX_ENEMIES = 24;
static constexpr int MAX_STRUCTS = 6;
static constexpr int MAX_PROPS   = 10;
static constexpr int MAX_POWS    = 4;
static constexpr int MAX_PICKUPS = 12;
static constexpr int MAX_EXPS    = 24;
static constexpr int MAX_MPROPS  = 36;

struct MetalSlugGame {
    GameState state = ST_MENU;
    int mission = 0;
    int menuSel = 0;
    float menuScroll = 0.0f;
    uint32_t tick = 0;

    // Hero state
    float px = 42.0f, py = GROUND_Y - 30.0f, vx = 0.0f, vy = 0.0f;
    bool onGround = true, facingRight = true, crouching = false, aimingUp = false;
    int hp = 5, maxHp = 5, lives = 3;
    int invulnT = 0, fireCd = 0, shootAnimT = 0, grenThrowT = 0, hurtAnimT = 0, knifeT = 0, grenCd = 0, runAnim = 0;
    WeaponId weapon = WP_PISTOL;
    int ammo = 999;
    int grenades = 10;

    // Campaign metrics
    int score = 0, powsRescued = 0, enemiesKilled = 0;
    float camX = 0.0f, shakeMag = 0.0f;
    int bannerT = 0;
    char bannerText[44];
    int stateTimer = 0;
    int waveCursor = 0;

    SlugVehicle tank;
    TacticalBoss boss;
    Bullet bullets[MAX_BULLETS];
    Enemy enemies[MAX_ENEMIES];
    Structure structs[MAX_STRUCTS];
    BattleProp props[MAX_PROPS];
    Pow pows[MAX_POWS];
    Pickup pickups[MAX_PICKUPS];
    Explosion exps[MAX_EXPS];
    MovingProp mprops[MAX_MPROPS];

    void spawnProp(int kind, float x, float y, float pvx, float pvy, float sz, float vrot, int life) {
        for (int i = 0; i < MAX_MPROPS; ++i) {
            if (!mprops[i].active) {
                mprops[i] = {true, kind, x, y, pvx, pvy, rndF() * 360.0f, vrot, sz, life, life};
                return;
            }
        }
    }

    void showBanner(const char* txt, int frames = 110) {
        std::strncpy(bannerText, txt, sizeof(bannerText) - 1);
        bannerText[sizeof(bannerText) - 1] = '\0';
        bannerT = frames;
    }

    void spawnExp(float x, float y, float sz = 40.0f, bool loud = false, bool isSpark = false) {
        for (int i = 0; i < MAX_EXPS; ++i) {
            if (!exps[i].active) {
                exps[i] = {true, x, y, sz, 0, 0, isSpark};
                break;
            }
        }
        if (loud) {
            shakeMag = fmaxf(shakeMag, sz >= 46.0f ? 5.5f : 3.0f);
            playSfx(SFX_SFX_EXPLOSION, sz >= 46.0f ? 116 : 92);
        }
    }

    void spawnPickup(float x, float y, int kind) {
        for (int i = 0; i < MAX_PICKUPS; ++i) {
            if (!pickups[i].active) {
                pickups[i] = {true, kind & 7, x, y - 10.0f, -2.6f, 620};
                return;
            }
        }
    }

    void spawnBullet(bool fromEnemy, int kind, float x, float y, float bvx, float bvy, int dmg, int life, bool flip = false) {
        for (int i = 0; i < MAX_BULLETS; ++i) {
            if (!bullets[i].active) {
                bullets[i] = {true, fromEnemy, kind, x, y, bvx, bvy, dmg, life, flip};
                return;
            }
        }
    }

    void spawnEnemy(EnemyKind kind, float x, bool startRelaxed = true) {
        for (int i = 0; i < MAX_ENEMIES; ++i) {
            if (!enemies[i].active) {
                int diffHp = (gSave.difficulty == 2) ? 2 : 0;
                int hp0 = 3 + (mission > 0 ? 1 : 0) + (diffHp > 0 ? 1 : 0);
                if (kind == EK_BULLDOZER) hp0 = 24 + mission * 5 + diffHp * 3;
                else if (isHeavyVehKind(kind)) hp0 = 16 + mission * 4 + diffHp * 2;
                else if (kind == EK_SHIELD || kind == EK_SPIDER || kind == EK_FLAMER) hp0 = 7 + mission * 2 + diffHp;
                else if (kind == EK_BAZOOKA || kind == EK_MORTAR || kind == EK_OFFICER) hp0 = 5 + mission + diffHp;
                else if (kind == EK_DOG || kind == EK_MONKEY) hp0 = 3 + diffHp;

                float ey = GROUND_Y - 30.0f;
                if (kind == EK_PARA) ey = 18.0f;
                else if (kind == EK_CHOPPER) ey = 46.0f;
                else if (kind == EK_BIPLANE) ey = 36.0f;
                else if (kind == EK_JETPACK) ey = 72.0f;
                else if (kind == EK_DRONE)   ey = 84.0f;

                Enemy& e = enemies[i];
                e.active = true; e.kind = kind;
                e.x = x; e.y = ey; e.baseY = ey; e.vx = 0.0f; e.vy = 0.0f;
                e.hp = hp0; e.maxHp = hp0;
                e.shootCd = 42 + rndInt(44);
                e.animT = rndInt(32); e.flashT = 0;
                e.facingRight = false;
                e.spotted = !startRelaxed || (kind != EK_RIFLE);
                e.gagKind = rndInt(5);
                e.panicT = 0; e.fireT = 0; e.reloadT = 0; e.blockT = 0; e.deadT = 0;
                return;
            }
        }
    }

    void killEnemyComical(Enemy& e) {
        if (e.deadT > 0) return;
        enemiesKilled++;
        bool heavy = isHeavyVehKind(e.kind) || e.kind == EK_DRONE || e.kind == EK_SPIDER;
        score += heavy ? 850 : 250;
        if (heavy) {
            e.deadT = (e.kind == EK_VEHICLE) ? 56 : 16;
            spawnExp(e.x + 26.0f, e.y + 14.0f, 54.0f, true);
            for (int k = 0; k < 3; ++k)
                spawnProp(4, e.x + 22.0f, e.y + 16.0f, (rndF()-0.5f)*3.6f, -3.4f-rndF()*2.0f, 14.0f, 18.0f, 55);
            spawnPickup(e.x + 16.0f, GROUND_Y - 16.0f, rndInt(8));
        } else {
            e.deadT = 44;
            e.vx = (px < e.x) ? 1.85f : -1.85f;
            e.vy = -3.4f;
            spawnExp(e.x + 14.0f, e.y + 14.0f, 30.0f, false, true);
            if (rndInt(100) < 28) spawnPickup(e.x + 8.0f, GROUND_Y - 16.0f, rndInt(8));
        }
    }

    void startMission(int mIdx, bool keepScore = false) {
        mission = (mIdx < 0) ? 0 : (mIdx % 3);
        loadMissionVRAM(mission);

        if (!keepScore) {
            score = 0;
            lives = (gSave.difficulty == 0) ? 4 : ((gSave.difficulty == 2) ? 2 : 3);
        }
        maxHp = (gSave.difficulty == 0) ? 6 : ((gSave.difficulty == 2) ? 4 : 5);
        hp = maxHp;
        px = 36.0f; py = GROUND_Y - 30.0f; vx = 0.0f; vy = 0.0f;
        onGround = true; facingRight = true; crouching = false; aimingUp = false;
        invulnT = 45; fireCd = 0; shootAnimT = 0; grenThrowT = 0; hurtAnimT = 0; knifeT = 0; grenCd = 0; runAnim = 0;
        weapon = WP_PISTOL; ammo = 999; grenades = 10;
        powsRescued = 0; enemiesKilled = 0;
        camX = 0.0f; shakeMag = 0.0f; waveCursor = 0; stateTimer = 0;

        std::memset(bullets, 0, sizeof(bullets));
        std::memset(enemies, 0, sizeof(enemies));
        std::memset(pickups, 0, sizeof(pickups));
        std::memset(exps, 0, sizeof(exps));
        std::memset(mprops, 0, sizeof(mprops));

        // 6 Destructible 8-Stage Watchtowers & Bunkers
        static const float SX[MAX_STRUCTS] = { 240.0f, 470.0f, 740.0f, 1010.0f, 1260.0f, 1460.0f };
        for (int i = 0; i < MAX_STRUCTS; ++i) {
            int mhp = 16 + mission * 5;
            structs[i] = {true, (i & 1), SX[i], GROUND_Y - 60.0f, mhp, mhp, 0, 0, (i + mission) & 7, false};
        }

        // 10 Interactive Battlefield Props (Explosive Oil Barrels, Ammo Crates, Tank Traps, Radio Towers, Desert Camel!)
        static const float BPX[MAX_PROPS] = { 170.0f, 345.0f, 520.0f, 665.0f, 835.0f, 955.0f, 1125.0f, 1210.0f, 1365.0f, 1520.0f };
        for (int i = 0; i < MAX_PROPS; ++i) {
            int pk = (i % 3 == 0) ? 0 : ((i % 3 == 1) ? 1 : ((i & 1) ? 2 : 3));
            if (mission == 1 && i == 1) pk = 4; // Comical chewing desert camel!
            props[i] = {true, pk, BPX[i], GROUND_Y - 34.0f, (pk == 0 ? 3 : 6), 0};
        }

        // 4 Captive POWs
        static const float PX[MAX_POWS] = { 320.0f, 630.0f, 1080.0f, 1390.0f };
        for (int i = 0; i < MAX_POWS; ++i) {
            pows[i] = {true, false, PX[i], GROUND_Y - 30.0f, 0, i % 4, false};
        }

        // Mission-Specific Iconic Rideable Metal Slug Mount!
        // M0: SV-001 Tank | M1: Camel Slug | M2: Slug Flyer VTOL Jet!
        SlugType st = (mission == 0) ? SLUG_TANK : ((mission == 1) ? SLUG_CAMEL : SLUG_FLYER);
        tank = {true, false, st, 560.0f, GROUND_Y - 52.0f, 0.0f, 4, 4, 0, 0, 0, 0, 0, 0, 0, true};

        // Multi-Part Tactical Boss
        int bScale = 1 + mission;
        int dAdd = (gSave.difficulty == 2) ? 18 : ((gSave.difficulty == 0) ? -10 : 0);
        boss.active = false; boss.triggered = false; boss.defeated = false;
        boss.x = WORLD_W - 94.0f;
        boss.baseY = (mission == 2) ? 46.0f : (GROUND_Y - 94.0f);
        boss.y = boss.baseY;
        boss.phaseT = 0.0f; boss.defeatBoomT = 0;
        boss.parts[0] = {true, -4.0f,  22.0f, 94.0f, 72.0f, 55 + bScale * 22 + dAdd, 55 + bScale * 22 + dAdd, 0, 70, 0};
        boss.parts[1] = {true,  8.0f, -10.0f, 52.0f, 44.0f, 26 + bScale * 12 + dAdd / 2, 26 + bScale * 12 + dAdd / 2, 0, 55, 0};
        boss.parts[2] = {true, -6.0f,  52.0f, 46.0f, 38.0f, 26 + bScale * 12 + dAdd / 2, 26 + bScale * 12 + dAdd / 2, 0, 85, 0};

        // Initial squad
        spawnEnemy(EK_RIFLE, 195.0f, true);
        spawnEnemy(mission == 0 ? EK_MONKEY : (mission == 1 ? EK_DOG : EK_SPIDER), 290.0f, false);

        state = ST_PLAYING;
        char bbuf[44];
        std::snprintf(bbuf, sizeof(bbuf), "MISSION %d: %s", mission + 1, MISSION_NAME[mission]);
        showBanner(bbuf, 130);
        setBgm(SFX_BGM_MISSION);
    }

    void hurtHero(int dmg) {
        if (invulnT > 0 || state != ST_PLAYING) return;
        if (tank.active && tank.occupied) {
            tank.hp -= dmg;
            tank.flashT = 10;
            invulnT = 32;
            shakeMag = 4.0f;
            playSfx(SFX_SFX_HIT, 112);
            if (tank.hp <= 0) {
                spawnExp(tank.x + 28.0f, tank.y + 24.0f, 58.0f, true);
                tank.active = false;
                tank.occupied = false;
                vy = -5.2f;
                onGround = false;
                invulnT = 75;
                showBanner("SLUG DESTROYED! EJECTED!", 90);
            }
            return;
        }
        hp -= dmg;
        invulnT = 55;
        hurtAnimT = 18;
        shakeMag = 3.5f;
        playSfx(SFX_SFX_HIT, 112);
        if (hp <= 0) {
            spawnExp(px + 14.0f, py + 14.0f, 40.0f, true);
            lives--;
            if (lives <= 0) {
                if (score > gSave.bestScore) { gSave.bestScore = score; writeSave(); }
                state = ST_GAME_OVER;
                stateTimer = 45;
                setBgm(SFX_NONE);
            } else {
                hp = maxHp;
                weapon = WP_PISTOL; ammo = 999;
                if (grenades < 5) grenades = 5;
                vy = -4.5f;
                invulnT = 110;
                showBanner("REINFORCEMENT DEPLOYED!", 85);
            }
        }
    }

    void fireHeroWeapon() {
        if (tank.active && tank.occupied) {
            if (tank.fireCd > 0) return;
            tank.fireCd = (tank.type == SLUG_FLYER) ? 4 : 5;
            float dir = tank.facingRight ? 1.0f : -1.0f;
            float bx = tank.x + (tank.facingRight ? 58.0f : 2.0f);
            float by = tank.y + 24.0f + (rndF() - 0.5f) * 3.0f;
            float bvx = aimingUp ? (dir * 2.4f) : (dir * 5.8f);
            float bvy = aimingUp ? -5.0f : ((rndF() - 0.5f) * 0.4f);
            spawnBullet(false, 0, bx, by, bvx, bvy, 2, 55, !tank.facingRight);
            spawnProp(0, tank.x + 28.0f, tank.y + 18.0f, -dir * (1.2f + rndF()), -2.2f - rndF(), 8.0f, 16.0f, 42);
            playSfx(SFX_SFX_HMG, 94);
            return;
        }

        if (fireCd <= 0 && knifeT <= 0) {
            for (int i = 0; i < MAX_ENEMIES; ++i) {
                if (!enemies[i].active || enemies[i].deadT > 0 || isHeavyVehKind(enemies[i].kind)) continue;
                float dx = enemies[i].x - px;
                float dy = fabsf(enemies[i].y - py);
                bool inFront = facingRight ? (dx >= -6.0f && dx <= 32.0f) : (dx <= 6.0f && dx >= -32.0f);
                if (inFront && dy < 24.0f) {
                    knifeT = 13;
                    fireCd = 14;
                    enemies[i].hp -= 6;
                    enemies[i].flashT = 6;
                    playSfx(SFX_SFX_KNIFE, 114);
                    if (enemies[i].hp <= 0) killEnemyComical(enemies[i]);
                    return;
                }
            }
        }

        if (fireCd > 0) return;
        shootAnimT = 10;
        if (weapon == WP_PISTOL || weapon == WP_HMG || weapon == WP_SHOTGUN) {
            float sdir = facingRight ? -1.0f : 1.0f;
            spawnProp(0, px + 14.0f, py + 12.0f, sdir * (0.9f + rndF() * 0.9f), -2.0f - rndF(), 7.0f, 18.0f, 38);
        }
        float dir = facingRight ? 1.0f : -1.0f;
        float bx = px + (facingRight ? 26.0f : 0.0f);
        float by = py + (crouching ? 18.0f : (aimingUp ? 0.0f : 12.0f));
        float bvx = aimingUp ? (vx * 0.35f) : (dir * 5.2f);
        float bvy = aimingUp ? -5.4f : 0.0f;
        if (aimingUp && fabsf(vx) > 0.4f) { bvx = dir * 3.8f; bvy = -3.8f; }

        switch (weapon) {
            case WP_PISTOL:
                fireCd = 10;
                spawnBullet(false, 0, bx, by, bvx, bvy, 2, 54, !facingRight);
                playSfx(SFX_SFX_PISTOL, 92);
                break;
            case WP_HMG:
                fireCd = 4;
                spawnBullet(false, 0, bx, by + (rndF() - 0.5f) * 4.0f, bvx * 1.1f, bvy + (rndF() - 0.5f) * 0.65f, 2, 54, !facingRight);
                playSfx(SFX_SFX_HMG, 88);
                ammo--;
                break;
            case WP_SHOTGUN:
                fireCd = 22;
                spawnBullet(false, 4, bx + dir * 12.0f, by - 4.0f, bvx * 0.55f, bvy * 0.55f, 11, 12, !facingRight);
                shakeMag = fmaxf(shakeMag, 2.2f);
                playSfx(SFX_SFX_SHOTGUN, 114);
                ammo--;
                break;
            case WP_ROCKET:
                fireCd = 18;
                spawnBullet(false, 1, bx, by - 2.0f, bvx * 0.80f, bvy * 0.80f, 9, 68, !facingRight);
                playSfx(SFX_SFX_ROCKET, 108);
                ammo--;
                break;
            case WP_FLAME:
                fireCd = 8;
                spawnBullet(false, 2, bx, by - 2.0f, bvx * 0.68f, bvy * 0.68f + (rndF() - 0.5f) * 0.5f, 5, 28, !facingRight);
                playSfx(SFX_SFX_FLAME, 96);
                ammo--;
                break;
        }
        if (weapon != WP_PISTOL && ammo <= 0) {
            weapon = WP_PISTOL;
            ammo = 999;
        }
    }

    void throwGrenadeOrCannon() {
        if (tank.active && tank.occupied) {
            if (tank.cannonCd > 0) return;
            tank.cannonCd = 28;
            tank.chargeT = 6;
            tank.recoilT = 16;
            float dir = tank.facingRight ? 1.0f : -1.0f;
            float by = tank.y + (tank.type == SLUG_FLYER ? 36.0f : 18.0f);
            float bvy = (tank.type == SLUG_FLYER) ? 1.8f : -2.2f;
            spawnBullet(false, 3, tank.x + (tank.facingRight ? 54.0f : 6.0f), by, dir * 4.4f, bvy, 14, 75, !tank.facingRight);
            shakeMag = fmaxf(shakeMag, 3.2f);
            playSfx(SFX_SFX_ROCKET, 114);
            return;
        }
        if (grenades <= 0 || grenCd > 0) return;
        grenades--;
        grenCd = 18;
        grenThrowT = 16;
        float dir = facingRight ? 1.0f : -1.0f;
        spawnBullet(false, 3, px + 14.0f, py + 8.0f, dir * 3.1f, -4.1f, 12, 72, !facingRight);
        playSfx(SFX_SFX_JUMP, 92);
    }

    void toggleSlugMount() {
        if (!tank.active) return;
        if (tank.occupied) {
            tank.occupied = false;
            px = tank.x + 16.0f;
            py = tank.y - 8.0f;
            vy = -4.2f;
            onGround = false;
            invulnT = 36;
            playSfx(SFX_SFX_JUMP, 96);
            showBanner("EJECTED FROM SLUG!", 65);
        } else {
            if (fabsf((px + 14.0f) - (tank.x + 30.0f)) < 46.0f && fabsf(py - tank.y) < 48.0f) {
                tank.occupied = true;
                invulnT = 24;
                playSfx(SFX_SFX_PICKUP, 108);
                char sb[44];
                std::snprintf(sb, sizeof(sb), "%s ONLINE!", SLUG_LABEL[tank.type]);
                showBanner(sb, 90);
            }
        }
    }

    void applySplashDamage(float cx, float cy, float radius, int dmg) {
        for (int i = 0; i < MAX_ENEMIES; ++i) {
            if (!enemies[i].active || enemies[i].deadT > 0) continue;
            float dx = (enemies[i].x + 16.0f) - cx;
            float dy = (enemies[i].y + 16.0f) - cy;
            if (dx * dx + dy * dy <= radius * radius) {
                enemies[i].hp -= dmg;
                enemies[i].flashT = 6;
                if (enemies[i].hp <= 0) killEnemyComical(enemies[i]);
            }
        }
        for (int i = 0; i < MAX_STRUCTS; ++i) {
            if (!structs[i].active || structs[i].hp <= 0) continue;
            float dx = (structs[i].x + 30.0f) - cx;
            float dy = (structs[i].y + 30.0f) - cy;
            if (dx * dx + dy * dy <= (radius + 22.0f) * (radius + 22.0f)) {
                structs[i].hp -= dmg;
                structs[i].flashT = 6;
                structs[i].hitShakeT = 8;
                if (structs[i].hp <= 0) {
                    structs[i].hp = 0;
                    score += 500;
                    spawnExp(structs[i].x + 30.0f, structs[i].y + 26.0f, 54.0f, true);
                    for (int dk = 0; dk < 4; ++dk)
                        spawnProp((structs[i].kind == 0 && (dk & 1) == 0) ? 3 : 4,
                                  structs[i].x + 28.0f, structs[i].y + 24.0f,
                                  (rndF() - 0.5f) * 3.8f, -3.8f - rndF() * 2.2f, 15.0f, (rndF() - 0.5f) * 24.0f, 70);
                    if (!structs[i].dropped) {
                        structs[i].dropped = true;
                        spawnPickup(structs[i].x + 24.0f, GROUND_Y - 18.0f, structs[i].dropKind);
                    }
                }
            }
        }
        // Chain-reaction explosive barrels!
        for (int i = 0; i < MAX_PROPS; ++i) {
            if (!props[i].active || props[i].kind == 4) continue;
            float dx = (props[i].x + 16.0f) - cx;
            float dy = (props[i].y + 16.0f) - cy;
            if (dx * dx + dy * dy <= (radius + 16.0f) * (radius + 16.0f)) {
                props[i].hp -= dmg;
                if (props[i].hp <= 0) {
                    props[i].active = false;
                    spawnExp(props[i].x + 16.0f, props[i].y + 12.0f, props[i].kind == 0 ? 60.0f : 36.0f, true);
                    if (props[i].kind == 1) spawnPickup(props[i].x + 8.0f, GROUND_Y - 16.0f, rndInt(8));
                }
            }
        }
        if (boss.active && !boss.defeated) {
            for (int p = 0; p < 3; ++p) {
                if (!boss.parts[p].alive) continue;
                float bx = boss.x + boss.parts[p].offX + boss.parts[p].w * 0.5f;
                float by = boss.y + boss.parts[p].offY + boss.parts[p].h * 0.5f;
                float dx = bx - cx, dy = by - cy;
                if (dx * dx + dy * dy <= (radius + 28.0f) * (radius + 28.0f)) {
                    damageBossPart(p, dmg);
                }
            }
        }
    }

    void damageBossPart(int pIdx, int rawDmg) {
        if (!boss.active || boss.defeated || !boss.parts[pIdx].alive) return;
        int eff = rawDmg;
        if (pIdx == 0 && (boss.parts[1].alive || boss.parts[2].alive)) eff = (rawDmg + 1) / 2;
        boss.parts[pIdx].hp -= eff;
        boss.parts[pIdx].flashT = 5;
        if (boss.parts[pIdx].hp <= 0) {
            boss.parts[pIdx].hp = 0;
            boss.parts[pIdx].alive = false;
            float ex = boss.x + boss.parts[pIdx].offX + boss.parts[pIdx].w * 0.5f;
            float ey = boss.y + boss.parts[pIdx].offY + boss.parts[pIdx].h * 0.5f;
            spawnExp(ex, ey, 58.0f, true);
            if (pIdx == 0) {
                boss.defeated = true;
                boss.defeatBoomT = 120;
                spawnProp(5, boss.x + 36.0f, boss.y + 8.0f, -0.45f, -2.2f, 34.0f, 0.0f, 220);
                for (int dk = 0; dk < 5; ++dk)
                    spawnProp(4, boss.x + 28.0f, boss.y + 32.0f, (rndF()-0.5f)*4.2f, -4.0f-rndF()*2.0f, 15.0f, 20.0f, 80);
                boss.parts[1].alive = false;
                boss.parts[2].alive = false;
                score += 4000 + mission * 1500;
                showBanner("BOSS DESTROYED!", 120);
                setBgm(SFX_NONE);
                playSfx(SFX_SFX_VICTORY, 120);
            } else {
                score += 1500;
                spawnPickup(boss.x - 45.0f, GROUND_Y - 20.0f, (pIdx == 1) ? 0 : 6);
                showBanner(pIdx == 1 ? "TURRET SMASHED! CORE EXPOSED!" : "MISSILE POD DESTROYED!", 85);
            }
        }
    }

    void spawnStagedWave(int w) {
        float spX = camX + SCR_W + 18.0f;
        if (spX > WORLD_W - 64.0f) spX = WORLD_W - 64.0f;

        if (mission == 0) { // JUNGLE OUTPOST
            if (w == 0) { spawnEnemy(EK_RIFLE, spX, true); spawnEnemy(EK_SNIPER, spX + 34.0f, false); }
            else if (w == 1) { spawnEnemy(EK_GRENADIER, spX, false); spawnEnemy(EK_FROGMAN, spX + 30.0f, false); spawnEnemy(EK_PARA, camX + 185.0f, false); }
            else if (w == 2) { spawnEnemy(EK_JEEP, spX + 10.0f, false); spawnEnemy(EK_MONKEY, spX + 48.0f, false); }
            else if (w == 3) { spawnEnemy(EK_OFFICER, spX, false); spawnEnemy(EK_FLAMER, spX + 28.0f, false); spawnEnemy(EK_CHOPPER, spX + 20.0f, false); }
            else if (w == 4) { spawnEnemy(EK_BAZOOKA, spX, false); spawnEnemy(EK_SHIELD, spX + 26.0f, false); spawnEnemy(EK_PARA, camX + 170.0f, false); }
            else if (w == 5) { spawnEnemy(EK_VEHICLE, spX + 16.0f, false); spawnEnemy(EK_MORTAR, spX + 54.0f, false); }
            else { spawnEnemy(EK_RIFLE, spX, true); spawnEnemy(EK_BIPLANE, spX + 24.0f, false); spawnEnemy(EK_DOG, spX + 42.0f, false); }
        } else if (mission == 1) { // DESERT CONVOY
            if (w == 0) { spawnEnemy(EK_RIFLE, spX, true); spawnEnemy(EK_GRENADIER, spX + 30.0f, false); }
            else if (w == 1) { spawnEnemy(EK_JEEP, spX + 12.0f, false); spawnEnemy(EK_DOG, spX + 44.0f, false); }
            else if (w == 2) { spawnEnemy(EK_BIPLANE, spX + 10.0f, false); spawnEnemy(EK_MORTAR, spX + 24.0f, false); spawnEnemy(EK_SNIPER, spX + 52.0f, false); }
            else if (w == 3) { spawnEnemy(EK_HOWITZER, spX + 18.0f, false); spawnEnemy(EK_OFFICER, spX + 46.0f, false); spawnEnemy(EK_PARA, camX + 180.0f, false); }
            else if (w == 4) { spawnEnemy(EK_BULLDOZER, spX + 16.0f, false); spawnEnemy(EK_BAZOOKA, spX + 58.0f, false); }
            else if (w == 5) { spawnEnemy(EK_CHOPPER, spX + 10.0f, false); spawnEnemy(EK_FLAMER, spX + 26.0f, false); spawnEnemy(EK_SHIELD, spX + 48.0f, false); }
            else { spawnEnemy(EK_VEHICLE, spX + 16.0f, false); spawnEnemy(EK_JETPACK, spX + 36.0f, false); }
        } else { // STEEL FORTRESS
            if (w == 0) { spawnEnemy(EK_SHIELD, spX, false); spawnEnemy(EK_DRONE, spX + 24.0f, false); }
            else if (w == 1) { spawnEnemy(EK_JETPACK, spX, false); spawnEnemy(EK_SPIDER, spX + 28.0f, false); spawnEnemy(EK_FLAMER, spX + 52.0f, false); }
            else if (w == 2) { spawnEnemy(EK_CHOPPER, spX + 10.0f, false); spawnEnemy(EK_BULLDOZER, spX + 24.0f, false); }
            else if (w == 3) { spawnEnemy(EK_OFFICER, spX, false); spawnEnemy(EK_BAZOOKA, spX + 28.0f, false); spawnEnemy(EK_DRONE, spX + 42.0f, false); }
            else if (w == 4) { spawnEnemy(EK_BIPLANE, spX + 12.0f, false); spawnEnemy(EK_HOWITZER, spX + 24.0f, false); spawnEnemy(EK_SPIDER, spX + 56.0f, false); }
            else if (w == 5) { spawnEnemy(EK_JETPACK, spX, false); spawnEnemy(EK_VEHICLE, spX + 28.0f, false); spawnEnemy(EK_MORTAR, spX + 64.0f, false); }
            else { spawnEnemy(EK_CHOPPER, spX + 12.0f, false); spawnEnemy(EK_SHIELD, spX + 24.0f, false); spawnEnemy(EK_FLAMER, spX + 48.0f, false); }
        }
    }

    void stepPlaying(u32 kd, u32 kh, bool touchFireGren, bool touchSlug, bool touchSwap) {
        tick++;
        if (bannerT > 0) bannerT--;
        if (invulnT > 0) invulnT--;
        if (fireCd > 0) fireCd--;
        if (shootAnimT > 0) shootAnimT--;
        if (grenThrowT > 0) grenThrowT--;
        if (hurtAnimT > 0) hurtAnimT--;
        if (knifeT > 0) knifeT--;
        if (grenCd > 0) grenCd--;
        if (tank.flashT > 0) tank.flashT--;
        if (tank.cannonCd > 0) tank.cannonCd--;
        if (tank.fireCd > 0) tank.fireCd--;
        if (tank.chargeT > 0) tank.chargeT--;
        if (tank.recoilT > 0) tank.recoilT--;
        if (tank.landT > 0) tank.landT--;
        if (shakeMag > 0.15f) shakeMag *= 0.85f; else shakeMag = 0.0f;

        if (touchSwap && weapon != WP_PISTOL) { weapon = WP_PISTOL; ammo = 999; showBanner("SWITCHED: PISTOL", 45); }
        if (touchSlug || (kd & KEY_L)) toggleSlugMount();

        crouching = (kh & KEY_DOWN) && onGround && !(tank.active && tank.occupied);
        aimingUp  = (kh & KEY_UP) != 0;
        float moveSpd = (tank.active && tank.occupied) ? (tank.type == SLUG_FLYER ? 2.45f : 2.20f) : (crouching ? 0.95f : 2.10f);

        vx = 0.0f;
        if (kh & KEY_LEFT)  { vx = -moveSpd; facingRight = false; }
        if (kh & KEY_RIGHT) { vx =  moveSpd; facingRight = true;  }

        if (tank.active && tank.occupied) {
            bool wasAir = (tank.y < GROUND_Y - 53.0f);
            tank.facingRight = facingRight;
            tank.x += vx;
            float minX = camX + 6.0f;
            float maxX = boss.triggered ? (WORLD_W - 115.0f) : (WORLD_W - 64.0f);
            tank.x = clampf(tank.x, minX, maxX);

            if (tank.type == SLUG_FLYER) {
                // Slug Flyer VTOL Jet can hover & fly freely!
                if (kh & KEY_A) tank.vy = clampf(tank.vy - 0.55f, -3.2f, 2.5f);
                else tank.vy = clampf(tank.vy + 0.18f, -3.2f, 2.6f);
                tank.y = clampf(tank.y + tank.vy, 22.0f, GROUND_Y - 52.0f);
                if (tank.y >= GROUND_Y - 52.0f) tank.vy = 0.0f;
            } else {
                if ((kd & KEY_A) && tank.y >= GROUND_Y - 53.0f) {
                    tank.vy = (tank.type == SLUG_CAMEL) ? -5.6f : -4.9f;
                    playSfx(SFX_SFX_JUMP, 96);
                }
                tank.vy += 0.30f;
                tank.y += tank.vy;
                if (tank.y >= GROUND_Y - 52.0f) {
                    tank.y = GROUND_Y - 52.0f;
                    if (wasAir) tank.landT = 10;
                    tank.vy = 0.0f;
                }
            }
            if (fabsf(vx) > 0.1f) tank.animT++;
            px = tank.x + 14.0f;
            py = tank.y + 12.0f;
            onGround = true;

            for (int i = 0; i < MAX_ENEMIES; ++i) {
                if (!enemies[i].active || enemies[i].deadT > 0 || isHeavyVehKind(enemies[i].kind)) continue;
                if (fabsf((tank.x + 28.0f) - (enemies[i].x + 14.0f)) < 28.0f && fabsf(tank.y + 34.0f - (enemies[i].y + 18.0f)) < 24.0f) {
                    killEnemyComical(enemies[i]);
                    playSfx(SFX_SFX_HIT, 96);
                }
            }
        } else {
            px += vx;
            float minX = camX + 4.0f;
            float maxX = boss.triggered ? (WORLD_W - 102.0f) : (WORLD_W - 32.0f);
            px = clampf(px, minX, maxX);
            if ((kd & KEY_A) && onGround) {
                vy = -5.85f;
                onGround = false;
                playSfx(SFX_SFX_JUMP, 90);
            }
            vy += 0.31f;
            py += vy;
            if (py >= GROUND_Y - 30.0f) {
                py = GROUND_Y - 30.0f;
                vy = 0.0f;
                onGround = true;
            }
            if (fabsf(vx) > 0.2f && onGround) runAnim++;
        }

        bool fireInput = (weapon == WP_HMG || weapon == WP_FLAME || (tank.active && tank.occupied))
                         ? ((kh & (KEY_Y | KEY_B)) != 0)
                         : ((kd & (KEY_Y | KEY_B)) != 0);
        if (fireInput) fireHeroWeapon();
        if (touchFireGren || (kd & (KEY_X | KEY_R))) throwGrenadeOrCannon();

        float targetCam = px - 92.0f;
        if (targetCam > camX) camX = targetCam;
        camX = clampf(camX, 0.0f, BOSS_CAM_X);

        static const float WAVE_X[7] = { 170.0f, 380.0f, 610.0f, 840.0f, 1080.0f, 1290.0f, 1460.0f };
        while (waveCursor < 7 && camX + 120.0f >= WAVE_X[waveCursor]) {
            spawnStagedWave(waveCursor);
            waveCursor++;
        }

        if (!boss.triggered && camX >= BOSS_CAM_X - 18.0f) {
            boss.triggered = true;
            boss.active = true;
            camX = BOSS_CAM_X;
            char bb[44];
            std::snprintf(bb, sizeof(bb), "WARNING! %s!", BOSS_NAME[mission]);
            showBanner(bb, 130);
            setBgm(SFX_BGM_BOSS);
        }

        // Update Bullets & Collisions
        for (int i = 0; i < MAX_BULLETS; ++i) {
            if (!bullets[i].active) continue;
            Bullet& b = bullets[i];
            if (b.kind == 3) b.vy += 0.22f;
            b.x += b.vx;
            b.y += b.vy;
            b.life--;

            if (!b.fromEnemy && b.kind == 3) {
                for (int e = 0; e < MAX_ENEMIES; ++e) {
                    if (enemies[e].active && enemies[e].deadT == 0 && enemies[e].kind == EK_RIFLE &&
                        fabsf(enemies[e].x - b.x) < 42.0f) {
                        enemies[e].gagKind = 5;
                        enemies[e].panicT = 20;
                    }
                }
            }

            if (b.y >= GROUND_Y - 6.0f) {
                if (b.kind == 3) {
                    spawnExp(b.x, GROUND_Y - 12.0f, 48.0f, true);
                    if (!b.fromEnemy) applySplashDamage(b.x, GROUND_Y - 12.0f, 40.0f, b.dmg);
                } else if (b.kind == 1) {
                    spawnExp(b.x, GROUND_Y - 10.0f, 38.0f, true);
                    if (!b.fromEnemy) applySplashDamage(b.x, GROUND_Y - 10.0f, 30.0f, b.dmg);
                }
                b.active = false;
                continue;
            }
            if (b.life <= 0 || b.x < camX - 32.0f || b.x > camX + SCR_W + 40.0f || b.y < -24.0f) {
                b.active = false;
                continue;
            }

            if (b.fromEnemy) {
                float hx = (tank.active && tank.occupied) ? (tank.x + 28.0f) : (px + 14.0f);
                float hy = (tank.active && tank.occupied) ? (tank.y + 26.0f) : (py + (crouching ? 20.0f : 15.0f));
                float rw = (tank.active && tank.occupied) ? 24.0f : 10.0f;
                float rh = (tank.active && tank.occupied) ? 20.0f : (crouching ? 9.0f : 13.0f);
                if (fabsf(b.x - hx) < rw && fabsf(b.y - hy) < rh) {
                    b.active = false;
                    hurtHero(1);
                }
                continue;
            }

            bool hitSomething = false;

            // Free Tied POWs
            for (int p = 0; p < MAX_POWS; ++p) {
                if (pows[p].active && !pows[p].freed &&
                    fabsf(b.x - (pows[p].x + 14.0f)) < 16.0f && fabsf(b.y - (pows[p].y + 16.0f)) < 18.0f) {
                    pows[p].freed = true;
                    pows[p].freeT = 0;
                    powsRescued++;
                    gSave.totalPows++;
                    score += 500;
                    playSfx(SFX_SFX_PICKUP, 114);
                    showBanner("POW FREED! THANK YOU!", 75);
                    if (b.kind == 0) { b.active = false; hitSomething = true; break; }
                }
            }
            if (hitSomething) continue;

            // Hit Interactive Battlefield Props (Explosive Barrels, Crates, Tank Traps, Radio Towers!)
            for (int pr = 0; pr < MAX_PROPS; ++pr) {
                if (!props[pr].active || props[pr].kind == 4) continue;
                if (fabsf(b.x - (props[pr].x + 18.0f)) < 18.0f && fabsf(b.y - (props[pr].y + 18.0f)) < 20.0f) {
                    props[pr].hp -= b.dmg;
                    props[pr].flashT = 5;
                    spawnExp(b.x, b.y, 18.0f, false, true);
                    if (props[pr].hp <= 0) {
                        props[pr].active = false;
                        score += 300;
                        if (props[pr].kind == 0) { // Explosive Red Fuel Oil Barrel!
                            spawnExp(props[pr].x + 18.0f, props[pr].y + 12.0f, 62.0f, true);
                            applySplashDamage(props[pr].x + 18.0f, props[pr].y + 12.0f, 64.0f, 16);
                            showBanner("FUEL BARREL BOOM!", 55);
                        } else {
                            spawnExp(props[pr].x + 18.0f, props[pr].y + 14.0f, 38.0f, true);
                            for (int dk = 0; dk < 2; ++dk)
                                spawnProp(props[pr].kind == 1 ? 3 : 4, props[pr].x + 16.0f, props[pr].y + 14.0f,
                                          (rndF()-0.5f)*3.0f, -3.0f-rndF(), 13.0f, 16.0f, 50);
                            if (props[pr].kind == 1 || props[pr].kind == 3)
                                spawnPickup(props[pr].x + 12.0f, GROUND_Y - 16.0f, rndInt(8));
                        }
                    } else {
                        playSfx(SFX_SFX_HIT, 74);
                    }
                    if (b.kind != 2 && b.kind != 4) { b.active = false; hitSomething = true; break; }
                }
            }
            if (hitSomething) continue;

            // Hit Enemies
            for (int e = 0; e < MAX_ENEMIES; ++e) {
                if (!enemies[e].active || enemies[e].deadT > 0) continue;
                float ew = isHeavyVehKind(enemies[e].kind) ? 30.0f : 15.0f;
                float eh = 19.0f;
                float ex = enemies[e].x + ew;
                float ey = enemies[e].y + 16.0f;
                if (fabsf(b.x - ex) < ew + 4.0f && fabsf(b.y - ey) < eh + 4.0f) {
                    bool blocked = (enemies[e].kind == EK_SHIELD && b.kind == 0 && b.vx > 0.0f && b.dmg <= 2);
                    if (blocked) {
                        enemies[e].blockT = 14;
                        spawnExp(b.x, b.y, 20.0f, false, true);
                    } else {
                        enemies[e].hp -= b.dmg;
                        enemies[e].flashT = 5;
                        enemies[e].spotted = true;
                        spawnExp(b.x, b.y, 18.0f, false, true);
                    }
                    if (b.kind == 1 || b.kind == 3) {
                        spawnExp(b.x, b.y, 44.0f, true);
                        applySplashDamage(b.x, b.y, 34.0f, b.dmg);
                    }
                    if (enemies[e].hp <= 0) killEnemyComical(enemies[e]);
                    else if (!blocked) playSfx(SFX_SFX_HIT, 82);
                    if (b.kind != 2 && b.kind != 4) { b.active = false; hitSomething = true; break; }
                }
            }
            if (hitSomething) continue;

            // Hit 8-Stage Destructible Structures
            for (int s = 0; s < MAX_STRUCTS; ++s) {
                if (!structs[s].active || structs[s].hp <= 0) continue;
                if (b.x >= structs[s].x + 6.0f && b.x <= structs[s].x + 58.0f &&
                    b.y >= structs[s].y + 6.0f && b.y <= structs[s].y + 60.0f) {
                    bool firstTowerHit = (structs[s].kind == 0 && structs[s].hp == structs[s].maxHp);
                    structs[s].hp -= b.dmg;
                    structs[s].flashT = 4;
                    structs[s].hitShakeT = 7;
                    if (firstTowerHit) {
                        spawnProp(2, structs[s].x + 42.0f, structs[s].y + 20.0f, 1.4f, -3.2f, 14.0f, 12.0f, 65);
                    } else if (rndInt(100) < 40) {
                        spawnProp(structs[s].kind == 0 ? 3 : 4, b.x, b.y, (rndF()-0.5f)*2.6f, -2.5f-rndF(), 12.0f, 14.0f, 45);
                    }
                    spawnExp(b.x, b.y, 20.0f, false, true);
                    if (b.kind == 1 || b.kind == 3) {
                        spawnExp(b.x, b.y, 44.0f, true);
                        applySplashDamage(b.x, b.y, 34.0f, b.dmg / 2);
                    }
                    if (structs[s].hp <= 0) {
                        structs[s].hp = 0;
                        score += 500;
                        spawnExp(structs[s].x + 30.0f, structs[s].y + 28.0f, 56.0f, true);
                        if (!structs[s].dropped) {
                            structs[s].dropped = true;
                            spawnPickup(structs[s].x + 24.0f, GROUND_Y - 18.0f, structs[s].dropKind);
                        }
                    } else {
                        playSfx(SFX_SFX_HIT, 76);
                    }
                    if (b.kind != 2 && b.kind != 4) { b.active = false; hitSomething = true; break; }
                }
            }
            if (hitSomething) continue;

            // Hit Multi-Part Tactical Boss
            if (boss.active && !boss.defeated) {
                for (int p = 2; p >= 0; --p) {
                    if (!boss.parts[p].alive) continue;
                    float bx0 = boss.x + boss.parts[p].offX;
                    float by0 = boss.y + boss.parts[p].offY;
                    if (b.x >= bx0 && b.x <= bx0 + boss.parts[p].w &&
                        b.y >= by0 && b.y <= by0 + boss.parts[p].h) {
                        damageBossPart(p, b.dmg);
                        if (b.kind == 1 || b.kind == 3) spawnExp(b.x, b.y, 42.0f, true);
                        else { spawnExp(b.x, b.y, 20.0f, false, true); playSfx(SFX_SFX_HIT, 84); }
                        if (b.kind != 2 && b.kind != 4) { b.active = false; break; }
                    }
                }
            }
        }

        // Update ALL 20 Enemy Unit Classes + Slapstick Comedy States!
        for (int i = 0; i < MAX_ENEMIES; ++i) {
            if (!enemies[i].active) continue;
            Enemy& e = enemies[i];
            if (e.flashT > 0) e.flashT--;
            if (e.fireT > 0) e.fireT--;
            if (e.reloadT > 0) e.reloadT--;
            if (e.blockT > 0) e.blockT--;
            e.animT++;

            if (e.deadT > 0) {
                e.deadT--;
                if (!isHeavyVehKind(e.kind)) {
                    e.x += e.vx;
                    e.vx *= 0.94f;
                    e.vy += 0.26f;
                    e.y += e.vy;
                    if (e.y >= GROUND_Y - 30.0f) { e.y = GROUND_Y - 30.0f; e.vy = 0.0f; }
                }
                if (e.deadT == 0) e.active = false;
                continue;
            }

            if (e.x > camX + SCR_W + 90.0f || e.x < camX - 60.0f) continue;

            float dx = px - e.x;
            float adx = fabsf(dx);

            // Aerial unit behaviors!
            if (e.kind == EK_PARA) {
                e.y += 0.72f;
                e.x += fastSin((float)e.animT * 0.08f) * 0.55f;
                if (e.y >= GROUND_Y - 30.0f) { e.y = GROUND_Y - 30.0f; e.kind = EK_RIFLE; e.spotted = true; }
                continue;
            }
            if (e.kind == EK_BIPLANE) {
                e.x -= 1.65f;
                e.y = e.baseY + fastSin((float)e.animT * 0.09f) * 7.0f;
                if (--e.shootCd <= 0) {
                    e.shootCd = 65;
                    spawnBullet(true, 3, e.x + 18.0f, e.y + 22.0f, -0.6f, 0.5f, 1, 95, true);
                }
                if (e.x < camX - 56.0f) e.active = false;
                continue;
            }
            if (e.kind == EK_CHOPPER || e.kind == EK_JETPACK || e.kind == EK_DRONE) {
                e.facingRight = (dx > 0.0f);
                e.y = e.baseY + fastSin((float)e.animT * 0.07f) * 10.0f;
                if (adx > 96.0f) e.x += (dx > 0.0f ? 0.75f : -0.75f);
                if (--e.shootCd <= 0) {
                    int baseCd = (gSave.difficulty == 0) ? 98 : ((gSave.difficulty == 2) ? 56 : 74);
                    e.shootCd = baseCd + rndInt(30);
                    float dlen = sqrtf(dx*dx + (py - e.y)*(py - e.y)); if (dlen < 1.0f) dlen = 1.0f;
                    int bk = (e.kind == EK_CHOPPER) ? 1 : 5;
                    spawnBullet(true, bk, e.x + 14.0f, e.y + 18.0f, (dx/dlen)*2.6f, ((py - e.y)/dlen)*2.6f, 1, 110, !e.facingRight);
                }
                continue;
            }

            // Camp gag -> Panic!
            if (!e.spotted) {
                if (adx < 142.0f) {
                    e.spotted = true;
                    e.panicT = 36;
                    playSfx(SFX_SFX_JUMP, 78);
                }
                continue;
            }
            if (e.panicT > 0) { e.panicT--; continue; }

            if (e.kind == EK_RIFLE && tank.active && tank.occupied && adx < 74.0f && e.hp <= 2) {
                e.gagKind = (e.animT & 32) ? 6 : 7;
                continue;
            }

            e.facingRight = (dx > 0.0f);
            float idealDist = (e.kind == EK_SNIPER || e.kind == EK_HOWITZER || e.kind == EK_MORTAR) ? 140.0f
                            : (e.kind == EK_FLAMER || e.kind == EK_DOG) ? 46.0f
                            : (isHeavyVehKind(e.kind) ? 105.0f : 86.0f);
            float spd = (e.kind == EK_DOG || e.kind == EK_JEEP) ? 1.15f
                      : (e.kind == EK_HOWITZER || e.kind == EK_SNIPER || e.kind == EK_MORTAR) ? 0.0f
                      : (isHeavyVehKind(e.kind) ? 0.58f : 0.75f);

            if (e.fireT == 0 && e.reloadT == 0 && spd > 0.0f) {
                if (adx > idealDist) e.x += (dx > 0.0f ? spd : -spd);
                else if (adx < idealDist - 24.0f && e.kind == EK_RIFLE) e.x += (dx > 0.0f ? -0.45f : 0.45f);
            }

            // Guard dog dash bite!
            if (e.kind == EK_DOG && adx < 24.0f && fabsf(py - e.y) < 20.0f) hurtHero(1);

            if (e.kind != EK_DOG && --e.shootCd <= 0) {
                int baseCd = (gSave.difficulty == 0) ? 105 : ((gSave.difficulty == 2) ? 58 : 78);
                e.shootCd = baseCd + rndInt(45);
                e.fireT = 22;
                if (e.kind == EK_RIFLE && rndInt(100) < 35) e.reloadT = 40;
                float dir = e.facingRight ? 1.0f : -1.0f;
                if (e.kind == EK_VEHICLE || e.kind == EK_GRENADIER || e.kind == EK_MORTAR || e.kind == EK_HOWITZER) {
                    spawnBullet(true, 3, e.x + 10.0f, e.y + 8.0f, dir * 2.5f, -2.5f, 1, 100, !e.facingRight);
                    playSfx(SFX_SFX_ROCKET, 76);
                } else if (e.kind == EK_BAZOOKA || e.kind == EK_BULLDOZER) {
                    spawnBullet(true, 1, e.x + 8.0f, e.y + 12.0f, dir * 2.4f, 0.0f, 1, 110, !e.facingRight);
                } else if (e.kind == EK_FLAMER) {
                    spawnBullet(true, 2, e.x + 6.0f, e.y + 14.0f, dir * 2.1f, 0.0f, 1, 34, !e.facingRight);
                } else if (e.kind == EK_SNIPER) {
                    spawnBullet(true, 5, e.x + 10.0f, e.y + 16.0f, dir * 3.6f, 0.0f, 1, 100);
                } else {
                    spawnBullet(true, 5, e.x + 12.0f, e.y + 14.0f, dir * 2.6f, 0.0f, 1, 100);
                }
            }
        }

        // Update Boss Multi-Part AI
        if (boss.active) {
            if (boss.defeated) {
                if (boss.defeatBoomT > 0) {
                    boss.defeatBoomT--;
                    if ((boss.defeatBoomT % 11) == 0)
                        spawnExp(boss.x + (rndF() - 0.3f) * 76.0f, boss.y + rndF() * 74.0f, 50.0f, true);
                    if (boss.defeatBoomT == 0) {
                        score += powsRescued * 1000;
                        if (score > gSave.bestScore) gSave.bestScore = score;
                        if (mission + 2 > gSave.unlockedMission && mission + 2 <= 3) gSave.unlockedMission = mission + 2;
                        writeSave();
                        state = (mission >= 2) ? ST_ALL_CLEAR : ST_MISSION_CLEAR;
                        stateTimer = 60;
                    }
                }
            } else {
                boss.phaseT += 1.0f / 60.0f;
                boss.y = boss.baseY + fastSin(boss.phaseT * (mission == 2 ? 2.0f : 3.0f)) * (mission == 2 ? 18.0f : 2.5f);
                int diffCd = (gSave.difficulty == 2) ? -14 : ((gSave.difficulty == 0) ? 18 : 0);
                for (int p = 0; p < 3; ++p) {
                    if (!boss.parts[p].alive) continue;
                    if (boss.parts[p].flashT > 0) boss.parts[p].flashT--;
                    if (boss.parts[p].fireT > 0) boss.parts[p].fireT--;
                    if (--boss.parts[p].shootCd <= 0) {
                        boss.parts[p].fireT = 26;
                        float ox = boss.x + boss.parts[p].offX + 6.0f;
                        float oy = boss.y + boss.parts[p].offY + boss.parts[p].h * 0.5f;
                        if (p == 1) {
                            boss.parts[p].shootCd = 68 + diffCd + rndInt(24);
                            spawnBullet(true, 5, ox, oy, -2.9f, 0.35f, 1, 110);
                            spawnBullet(true, 5, ox, oy, -2.6f, 0.95f, 1, 110);
                        } else if (p == 2) {
                            boss.parts[p].shootCd = 88 + diffCd + rndInt(30);
                            spawnBullet(true, 1, ox, oy, -2.5f, 0.0f, 1, 115, true);
                            playSfx(SFX_SFX_ROCKET, 80);
                        } else {
                            bool enraged = (!boss.parts[1].alive && !boss.parts[2].alive);
                            boss.parts[p].shootCd = (enraged ? 48 : 96) + diffCd;
                            float ddx = (px + 12.0f) - ox, ddy = (py + 12.0f) - oy;
                            float d = sqrtf(ddx * ddx + ddy * ddy); if (d < 1.0f) d = 1.0f;
                            spawnBullet(true, 5, ox, oy, (ddx / d) * 3.0f, (ddy / d) * 3.0f, 1, 120);
                            if (enraged) spawnBullet(true, 3, ox, oy, -3.2f, -2.6f, 1, 100, true);
                        }
                    }
                }
            }
        }

        // Update Structures, Props, POWs & Pickups
        for (int i = 0; i < MAX_STRUCTS; ++i) {
            if (structs[i].flashT > 0) structs[i].flashT--;
            if (structs[i].hitShakeT > 0) structs[i].hitShakeT--;
        }
        for (int i = 0; i < MAX_PROPS; ++i) if (props[i].flashT > 0) props[i].flashT--;
        for (int i = 0; i < MAX_POWS; ++i) {
            if (!pows[i].active) continue;
            if (pows[i].freed) {
                pows[i].freeT++;
                if (pows[i].freeT == 32 && !pows[i].dropped) {
                    pows[i].dropped = true;
                    spawnPickup(pows[i].x + 18.0f, GROUND_Y - 16.0f, pows[i].dropKind);
                }
                if (pows[i].freeT >= 56) {
                    pows[i].x -= 1.85f;
                    if (pows[i].x < camX - 36.0f) pows[i].active = false;
                }
            }
        }
        for (int i = 0; i < MAX_PICKUPS; ++i) {
            if (!pickups[i].active) continue;
            pickups[i].vy += 0.22f;
            pickups[i].y += pickups[i].vy;
            if (pickups[i].y >= GROUND_Y - 18.0f) { pickups[i].y = GROUND_Y - 18.0f; pickups[i].vy = 0.0f; }
            if (--pickups[i].life <= 0) { pickups[i].active = false; continue; }

            float hx = (tank.active && tank.occupied) ? (tank.x + 28.0f) : (px + 14.0f);
            float hy = (tank.active && tank.occupied) ? (tank.y + 30.0f) : (py + 16.0f);
            if (fabsf(pickups[i].x + 10.0f - hx) < 24.0f && fabsf(pickups[i].y + 10.0f - hy) < 24.0f) {
                int k = pickups[i].kind;
                pickups[i].active = false;
                score += 200;
                playSfx(SFX_SFX_PICKUP, 114);
                if (k == 0)      { weapon = WP_HMG;     ammo = 160; showBanner(WEAPON_NAME[WP_HMG], 85); }
                else if (k == 1) { weapon = WP_SHOTGUN; ammo = 28;  showBanner(WEAPON_NAME[WP_SHOTGUN], 85); }
                else if (k == 2) { weapon = WP_ROCKET;  ammo = 26;  showBanner(WEAPON_NAME[WP_ROCKET], 85); }
                else if (k == 3) { weapon = WP_FLAME;   ammo = 36;  showBanner(WEAPON_NAME[WP_FLAME], 85); }
                else if (k == 4) { grenades += 10; if (grenades > 30) grenades = 30; showBanner("+10 GRENADES!", 70); }
                else if (k == 5) { if (hp < maxHp) hp++; if (tank.active && tank.occupied && tank.hp < tank.maxHp) tank.hp++; showBanner("MEDKIT! ARMOR REPAIRED!", 70); }
                else if (k == 6) { hp = clampi(hp + 2, 1, maxHp); showBanner("ROAST TURKEY! +2 HP!", 75); }
                else             { score += 1500; showBanner("GOLD TREASURE! +1500!", 75); }
            }
        }

        // Emit Exhaust Smoke Rings
        if (tank.active && tank.type == SLUG_TANK && (tick % 16) == 0) {
            float sxp = tank.x + (tank.facingRight ? 4.0f : 60.0f);
            spawnProp(1, sxp, tank.y + 24.0f, tank.facingRight ? -0.55f : 0.55f, -0.55f, 13.0f, 2.5f, 42);
        }
        if ((tick % 22) == 0) {
            for (int i = 0; i < MAX_ENEMIES; ++i) {
                if (enemies[i].active && enemies[i].deadT == 0 && (enemies[i].kind == EK_VEHICLE || enemies[i].kind == EK_BULLDOZER) &&
                    enemies[i].x > camX - 40.0f && enemies[i].x < camX + SCR_W + 40.0f) {
                    spawnProp(1, enemies[i].x + 48.0f, enemies[i].y - 6.0f, 0.45f, -0.60f, 13.0f, -2.5f, 40);
                }
            }
            if (boss.active && !boss.defeated)
                spawnProp(1, boss.x + 70.0f, boss.y + 12.0f, 0.55f, -0.75f, 16.0f, 3.0f, 48);
        }

        // Update MovingProp physics
        for (int i = 0; i < MAX_MPROPS; ++i) {
            if (!mprops[i].active) continue;
            MovingProp& mp = mprops[i];
            mp.life--;
            if (mp.life <= 0) { mp.active = false; continue; }
            if (mp.kind == 1) {
                mp.x += mp.vx; mp.y += mp.vy; mp.size += 0.22f; mp.rot += mp.vrot;
            } else if (mp.kind == 5) {
                if (mp.vy < 0.42f) mp.vy += 0.08f;
                mp.x += mp.vx + fastSin((float)tick * 0.07f) * 0.55f;
                mp.y += mp.vy;
                mp.rot = fastSin((float)tick * 0.07f) * 14.0f;
                if (mp.y >= GROUND_Y - 14.0f) { mp.y = GROUND_Y - 14.0f; mp.vy = 0.0f; mp.vx = 0.0f; }
            } else {
                mp.vy += 0.24f; mp.x += mp.vx; mp.y += mp.vy; mp.rot += mp.vrot;
                if (mp.y >= GROUND_Y - 4.0f) {
                    mp.y = GROUND_Y - 4.0f; mp.vy = -mp.vy * 0.42f; mp.vx *= 0.72f; mp.vrot *= 0.65f;
                }
            }
        }

        // Update Explosions & Sparks
        for (int i = 0; i < MAX_EXPS; ++i) {
            if (!exps[i].active) continue;
            if (++exps[i].tick >= (exps[i].isSpark ? 2 : 3)) {
                exps[i].tick = 0;
                int lim = exps[i].isSpark ? 3 : 8;
                if (++exps[i].frame >= lim) exps[i].active = false;
            }
        }
    }

    // =========================================================================
    // TOP SCREEN 3D HARDWARE RENDERER (REAL ILLUSTRATED BGS + 200 HD SPRITES!)
    // =========================================================================
    void renderTopScreen3D() {
        glClearColor(2, 4, 8, 31);
        glViewport(0, 0, 255, 191);
        glMatrixMode(GL_PROJECTION);
        glLoadIdentity();
        glOrtho(0.0f, 4.0f, 3.0f, 0.0f, -4.0f, 4.0f);
        glMatrixMode(GL_MODELVIEW);
        glLoadIdentity();

        float sx = (shakeMag > 0.1f) ? (fastSin(menuScroll * 18.0f + (float)runAnim) * shakeMag) : 0.0f;
        float sy = (shakeMag > 0.1f) ? (fastCos(menuScroll * 21.0f + (float)runAnim) * shakeMag * 0.7f) : 0.0f;
        float cX = (state == ST_MENU) ? menuScroll : (camX + sx);

        int m = (state == ST_MENU) ? 0 : (mission % 3);
        GfxId bgSky = (GfxId)(GFX_BG0_SKY + m * 2);
        GfxId bgGnd = (GfxId)(GFX_BG0_GND + m * 2);

        // Layer 0: REAL 16-Bit Illustrated Metal Slug Panorama (256x128 RGB256, 0.35x Parallax Scroll!)
        drawSprite(bgSky, 0.0f, sy, 256.0f, 160.0f, false, 255, 255, 255, 31, 0, 0.10f, (cX * 0.35f) / 256.0f, 1.0f);
        // Layer 1: REAL Illustrated Scrolling Road / Decking (128x32 RGB256, 1.0x Scroll!)
        drawSprite(bgGnd, 0.0f, GROUND_Y + sy, 256.0f, 32.0f, false, 255, 255, 255, 31, 2, 0.40f, cX / 128.0f, 2.0f);

        // Layer 2: Living Animated Mission Props (REAL Nano Banana Palm / Tumbleweed / Radar!)
        if (m == 0) {
            for (int k = 0; k < 7; ++k) {
                float px_e = 110.0f + k * 255.0f - cX * 0.68f;
                if (px_e > -48.0f && px_e < SCR_W + 48.0f) {
                    float sway = fastSin((float)tick * 0.045f + (float)k * 1.3f) * 8.0f;
                    drawSpriteRot(GFX_PART_ENV_PALM, px_e, 108.0f + sy, 46.0f, 46.0f, sway, (k & 1) != 0, 255, 255, 255, 31, 3, 0.34f);
                }
            }
        } else if (m == 1) {
            for (int k = 0; k < 2; ++k) {
                float tx_e = 280.0f - fmodf((float)tick * (1.2f + k * 0.4f) + k * 140.0f, 340.0f);
                float ty_e = GROUND_Y - 12.0f - fabsf(fastSin((float)tick * 0.14f + k * 2.0f)) * 9.0f;
                drawSpriteRot(GFX_PART_ENV_TUMBLE, tx_e, ty_e + sy, 24.0f, 24.0f, -(float)tick * 6.0f, false, 255, 255, 255, 29, 3, 0.55f);
            }
        } else {
            for (int k = 0; k < 6; ++k) {
                float rx_e = 140.0f + k * 260.0f - cX * 0.65f;
                if (rx_e > -36.0f && rx_e < SCR_W + 36.0f) {
                    float scan = fastSin((float)tick * 0.05f + k * 1.7f) * 28.0f;
                    drawSpriteRot(GFX_PART_ENV_RADAR, rx_e, 110.0f + sy, 34.0f, 34.0f, scan, false, 255, 255, 255, 31, 3, 0.34f);
                }
            }
        }

        if (state == ST_MENU) {
            float bob = fastSin(menuScroll * 0.08f) * 2.5f;
            drawSprite(GFX_LOGO_LEFT,   0.0f, 12.0f + bob, 128.0f, 64.0f, false, 255, 255, 255, 31, 10, 2.2f);
            drawSprite(GFX_LOGO_RIGHT, 128.0f, 12.0f + bob, 128.0f, 64.0f, false, 255, 255, 255, 31, 11, 2.2f);

            int f4 = (((int)menuScroll) >> 2) & 3;
            int f8 = (((int)menuScroll) >> 2) & 7;
            drawSprite(GFX_SLUG_FLYER, 14.0f, 82.0f + fastSin(menuScroll * 0.07f) * 5.0f, 48.0f, 40.0f, false, 255, 255, 255, 31, 11, 1.4f);
            drawSprite((GfxId)(GFX_SLUG_TANK_0 + f4), 26.0f, GROUND_Y - 56.0f, 66.0f, 62.0f, false, 255, 255, 255, 31, 12, 1.5f);
            drawSprite((GfxId)(GFX_HERO_RUN_0 + f8), 114.0f, GROUND_Y - 40.0f, 42.0f, 42.0f, false, 255, 255, 255, 31, 13, 1.6f);
            drawSprite((GfxId)(GFX_REBEL_PANIC_0 + f4), 184.0f, GROUND_Y - 40.0f, 42.0f, 42.0f, false, 255, 255, 255, 31, 14, 1.6f);

            drawQuadColor(24.0f, 174.0f, 208.0f, 14.0f, 8, 16, 26, 26, 20, 2.8f);
            drawTextTop(38.0f, 178.0f, "SELECT MISSION ON BOTTOM SCREEN", 255, 230, 100, 1.0f, 3.1f);
            return;
        }

        // Layer 3: 8-Stage Destructible Structures + Fluttering Flags + Interactive Props!
        for (int i = 0; i < MAX_STRUCTS; ++i) {
            if (!structs[i].active) continue;
            float rx = structs[i].x - cX;
            if (rx < -70.0f || rx > SCR_W + 16.0f) continue;
            int st8 = 7;
            if (structs[i].hp > 0) {
                float frac = 1.0f - (float)structs[i].hp / (float)structs[i].maxHp;
                st8 = clampi((int)(frac * 7.0f), 0, 6);
                if (st8 == 0 && structs[i].hitShakeT > 0) st8 = 1;
            }
            GfxId gid = (GfxId)((structs[i].kind == 0 ? GFX_STRUCT_TOWER_0 : GFX_STRUCT_BUNKER_0) + st8);
            float sh = (structs[i].hitShakeT > 0) ? ((structs[i].hitShakeT & 1) ? 1.5f : -1.5f) : 0.0f;
            u8 tint = (structs[i].flashT > 0) ? 255 : 245;
            u8 tg   = (structs[i].flashT > 0) ? 165 : 245;
            drawSprite(gid, rx + sh, structs[i].y + sy, 66.0f, 66.0f, false, tint, tg, tg, 31, 4, 0.80f);
            if (structs[i].hp > structs[i].maxHp / 2) {
                GfxId fgId = (GfxId)(GFX_PART_FLAG_0 + (((tick + i * 7) >> 3) & 1));
                float fw = fastSin((float)tick * 0.14f + (float)i) * 5.0f;
                drawSpriteRot(fgId, rx + sh + 18.0f, structs[i].y + (structs[i].kind == 0 ? 4.0f : 12.0f) + sy,
                              22.0f, 22.0f, fw, false, 255, 255, 255, 31, 5, 0.84f);
            }
        }
        for (int i = 0; i < MAX_PROPS; ++i) {
            if (!props[i].active) continue;
            float rx = props[i].x - cX;
            if (rx < -46.0f || rx > SCR_W + 16.0f) continue;
            GfxId pid = (props[i].kind == 0) ? GFX_PROP_BARREL
                      : (props[i].kind == 1) ? GFX_PROP_CRATES
                      : (props[i].kind == 2) ? GFX_PROP_TRAP
                      : (props[i].kind == 3) ? GFX_PROP_RADIO
                      :                        GFX_CRITTER_CAMEL;
            bool fl = (props[i].flashT > 0);
            float sz = (props[i].kind == 4) ? 46.0f : 36.0f;
            float dy = (props[i].kind == 4) ? -10.0f : -2.0f;
            drawSprite(pid, rx, props[i].y + dy + sy, sz, sz, false, 255, fl ? 120 : 255, fl ? 120 : 255, 31, 6, 0.88f);
        }

        // Layer 4: Multi-Part Tactical Bosses + Articulated Moving Parts!
        if (boss.active) {
            float bx = boss.x - cX;
            int bf = ((int)(boss.phaseT * 6.0f)) & 3;
            if (boss.defeated) bf = (boss.defeatBoomT > 40) ? 6 : 7;
            else if (boss.parts[0].hp < boss.parts[0].maxHp / 3) bf = 6;
            else if (boss.parts[0].fireT > 12) bf = 5;
            else if (boss.parts[0].fireT > 0) bf = 4;

            GfxId bodyId = (m == 0) ? (GfxId)(GFX_BOSS0_BODY_0 + bf)
                         : (m == 1) ? (GfxId)(GFX_BOSS1_BODY_0 + bf)
                         :            (GfxId)(GFX_BOSS2_BODY_0 + bf);
            bool fl0 = (boss.parts[0].flashT > 0);
            drawSprite(bodyId, bx + boss.parts[0].offX, boss.y + boss.parts[0].offY + sy,
                       boss.parts[0].w, boss.parts[0].h, false,
                       255, fl0 ? 130 : 255, fl0 ? 130 : 255, 31, 5, 0.90f);

            for (int p = 1; p <= 2; ++p) {
                int tf = 0;
                if (!boss.parts[p].alive) tf = 3;
                else if (boss.parts[p].fireT > 14) tf = 2;
                else if (boss.parts[p].fireT > 0) tf = 1;
                GfxId pid = (p == 1) ? (GfxId)(GFX_BOSS0_TURRET_0 + tf) : (GfxId)(GFX_BOSS0_POD_0 + tf);
                bool flp = (boss.parts[p].flashT > 0);
                if (m == 0 || boss.parts[p].alive) {
                    drawSprite(pid, bx + boss.parts[p].offX, boss.y + boss.parts[p].offY + sy,
                               boss.parts[p].w, boss.parts[p].h, false,
                               255, flp ? 130 : 255, flp ? 130 : 255, 31, 5 + p, 0.96f + p * 0.04f);
                }
            }

            if (!boss.defeated) {
                if (m == 0) {
                    float clawAng = fastSin(boss.phaseT * 4.2f) * 16.0f - (boss.parts[0].fireT > 0 ? 14.0f : 0.0f);
                    bool clawOpen = (boss.parts[0].fireT > 0) || (((tick >> 4) & 1) == 0);
                    drawSpriteRot(clawOpen ? GFX_PART_CRAB_CLAW_OPEN : GFX_PART_CRAB_CLAW_SHUT,
                                  bx - 12.0f, boss.y + 62.0f + sy, 42.0f, 38.0f, clawAng, false, 255, 255, 255, 31, 8, 1.04f);
                    if (boss.parts[0].fireT > 10) {
                        GfxId lId = (GfxId)(GFX_PART_BOSS_LASER_0 + ((tick >> 1) & 1));
                        drawSprite(lId, bx - 104.0f, boss.y + 40.0f + sy, 110.0f, 22.0f, false, 255, 255, 255, 28, 9, 1.12f);
                    }
                } else if (m == 1) {
                    float wAng = -boss.phaseT * 140.0f;
                    drawSpriteRot(GFX_PART_TANK_WHEEL, bx + 18.0f, boss.y + 84.0f + sy, 16.0f, 16.0f, wAng, false, 255, 255, 255, 31, 8, 1.04f);
                    drawSpriteRot(GFX_PART_TANK_WHEEL, bx + 62.0f, boss.y + 84.0f + sy, 16.0f, 16.0f, wAng, false, 255, 255, 255, 31, 8, 1.04f);
                } else {
                    GfxId rId = (GfxId)(GFX_PART_ROTOR_0 + ((tick >> 1) & 1));
                    drawSprite(rId, bx + 4.0f,  boss.y + 12.0f + sy, 44.0f, 18.0f, false, 255, 255, 255, 29, 8, 1.06f);
                    drawSprite(rId, bx + 48.0f, boss.y + 10.0f + sy, 44.0f, 18.0f, false, 255, 255, 255, 29, 8, 1.06f);
                    float jfSc = 18.0f + (float)((tick & 3) * 3);
                    drawSprite(GFX_PART_JET_FLAME_0, bx + 80.0f, boss.y + 42.0f + sy, jfSc, 18.0f, false, 255, 255, 255, 29, 9, 1.02f);
                }
            }
        }

        // Layer 5: POWs & Pickups
        for (int i = 0; i < MAX_POWS; ++i) {
            if (!pows[i].active) continue;
            float rx = pows[i].x - cX;
            if (rx < -42.0f || rx > SCR_W + 16.0f) continue;
            GfxId pId = !pows[i].freed
                        ? (GfxId)(GFX_POW_0 + ((tick >> 4) & 1))
                        : (GfxId)(GFX_POW_2 + clampi(pows[i].freeT / 10, 0, 5));
            drawSprite(pId, rx - 3.0f, pows[i].y - 8.0f + sy, 40.0f, 40.0f, false, 255, 255, 255, 31, 8, 1.05f);
        }
        for (int i = 0; i < MAX_PICKUPS; ++i) {
            if (!pickups[i].active) continue;
            float rx = pickups[i].x - cX;
            if (rx < -24.0f || rx > SCR_W + 16.0f) continue;
            float bob = fastSin((float)pickups[i].life * 0.2f) * 2.0f;
            drawSprite((GfxId)(GFX_PICK_H + (pickups[i].kind & 7)), rx, pickups[i].y + bob - 4.0f + sy, 22.0f, 22.0f, false, 255, 255, 255, 31, 9, 1.10f);
        }

        // Layer 6: ALL 20 Enemy Unit Classes & Vehicles!
        for (int i = 0; i < MAX_ENEMIES; ++i) {
            if (!enemies[i].active) continue;
            const Enemy& e = enemies[i];
            float rx = e.x - cX;
            if (rx < -76.0f || rx > SCR_W + 16.0f) continue;

            GfxId gid = GFX_REBEL_RUN_0;
            float ew = 42.0f, eh = 42.0f, ox = -5.0f, oy = -10.0f;
            float bobY = (!isAerialKind(e.kind) && e.deadT == 0 && ((e.animT >> 3) & 1)) ? -1.5f : 0.0f;

            if (e.kind == EK_VEHICLE) {
                ew = 74.0f; eh = 50.0f; ox = -6.0f; oy = -18.0f;
                if (e.deadT > 0)       gid = GFX_HALFTRACK_WRECK;
                else if (e.hp <= e.maxHp / 3) gid = GFX_HALFTRACK_DMG;
                else if (e.fireT > 10) gid = GFX_HALFTRACK_FIRE;
                else if (e.flashT > 0) gid = GFX_HALFTRACK_PANIC;
                else                   gid = (GfxId)(GFX_HALFTRACK_0 + ((e.animT >> 2) & 3));
            } else if (e.kind == EK_CHOPPER)   { gid = GFX_VEH_CHOPPER;  ew = 64.0f; eh = 46.0f; ox = -8.0f; oy = -8.0f; }
            else if (e.kind == EK_JEEP)        { gid = GFX_VEH_JEEP;     ew = 58.0f; eh = 46.0f; ox = -6.0f; oy = -14.0f; }
            else if (e.kind == EK_BIPLANE)     { gid = GFX_VEH_BIPLANE;  ew = 58.0f; eh = 42.0f; ox = -8.0f; oy = -6.0f; }
            else if (e.kind == EK_DRONE)       { gid = GFX_VEH_DRONE;    ew = 38.0f; eh = 38.0f; ox = -4.0f; oy = -4.0f; }
            else if (e.kind == EK_HOWITZER)    { gid = GFX_VEH_HOWITZER; ew = 56.0f; eh = 46.0f; ox = -6.0f; oy = -14.0f; }
            else if (e.kind == EK_BULLDOZER)   { gid = GFX_VEH_BULLDOZER; ew = 68.0f; eh = 52.0f; ox = -8.0f; oy = -20.0f; }
            else if (e.kind == EK_GRENADIER)   { gid = (e.deadT > 0) ? (GfxId)(GFX_REBEL_DIE_0 + clampi((44 - e.deadT)/11, 0, 3)) : GFX_ENEMY_GRENADIER; }
            else if (e.kind == EK_FLAMER)      { gid = (e.deadT > 0) ? (GfxId)(GFX_REBEL_DIE_0 + clampi((44 - e.deadT)/11, 0, 3)) : GFX_ENEMY_FLAMER; }
            else if (e.kind == EK_OFFICER)     { gid = (e.deadT > 0) ? (GfxId)(GFX_REBEL_DIE_0 + clampi((44 - e.deadT)/11, 0, 3)) : GFX_ENEMY_OFFICER; }
            else if (e.kind == EK_SNIPER)      { gid = (e.deadT > 0) ? (GfxId)(GFX_REBEL_DIE_0 + clampi((44 - e.deadT)/11, 0, 3)) : GFX_ENEMY_SNIPER; }
            else if (e.kind == EK_PARA)        { gid = GFX_ENEMY_PARA; ew = 46.0f; eh = 48.0f; }
            else if (e.kind == EK_JETPACK)     { gid = GFX_ENEMY_JETPACK; }
            else if (e.kind == EK_MORTAR)      { gid = (e.deadT > 0) ? (GfxId)(GFX_REBEL_DIE_0 + clampi((44 - e.deadT)/11, 0, 3)) : GFX_ENEMY_MORTAR; }
            else if (e.kind == EK_FROGMAN)     { gid = (e.deadT > 0) ? (GfxId)(GFX_REBEL_DIE_0 + clampi((44 - e.deadT)/11, 0, 3)) : GFX_ENEMY_FROGMAN; }
            else if (e.kind == EK_DOG)         { gid = GFX_CRITTER_DOG; ew = 34.0f; eh = 34.0f; oy = -2.0f; }
            else if (e.kind == EK_MONKEY)      { gid = GFX_CRITTER_MONKEY; ew = 36.0f; eh = 36.0f; oy = -4.0f; }
            else if (e.kind == EK_SPIDER)      { gid = GFX_CRITTER_SPIDER; ew = 40.0f; eh = 40.0f; oy = -8.0f; }
            else if (e.kind == EK_BAZOOKA) {
                if (e.deadT > 0)       gid = (GfxId)(GFX_REBEL_DIE_0 + clampi((44 - e.deadT) / 11, 0, 3));
                else if (e.fireT > 12) gid = GFX_BAZOOKA_2;
                else if (e.fireT > 0)  gid = GFX_BAZOOKA_3;
                else if (e.shootCd < 24) gid = GFX_BAZOOKA_1;
                else                   gid = GFX_BAZOOKA_0;
            } else if (e.kind == EK_SHIELD) {
                if (e.deadT > 0)       gid = GFX_SHIELD_3;
                else if (e.blockT > 0) gid = GFX_SHIELD_1;
                else if (e.fireT > 0)  gid = GFX_SHIELD_2;
                else                   gid = GFX_SHIELD_0;
            } else {
                if (e.deadT > 0)       gid = (GfxId)(GFX_REBEL_DIE_0   + clampi((44 - e.deadT) / 11, 0, 3));
                else if (!e.spotted)   gid = (GfxId)(GFX_REBEL_GAG_SAUSAGE + (e.gagKind & 7));
                else if (e.panicT > 0) gid = (e.gagKind == 5) ? GFX_REBEL_GAG_GRENADE
                                           : (GfxId)(GFX_REBEL_PANIC_0 + clampi((36 - e.panicT) / 9, 0, 3));
                else if (e.gagKind >= 6 && tank.active && tank.occupied && e.hp <= 2)
                                       gid = (GfxId)(GFX_REBEL_GAG_SAUSAGE + (e.gagKind & 7));
                else if (e.fireT > 14) gid = GFX_REBEL_FIRE;
                else if (e.fireT > 6)  gid = GFX_REBEL_RECOIL;
                else if (e.reloadT > 0) gid = GFX_REBEL_RELOAD;
                else if (e.shootCd < 20) gid = GFX_REBEL_AIM;
                else                   gid = (GfxId)(GFX_REBEL_RUN_0 + ((e.animT >> 2) & 3));
            }

            bool fl = (e.flashT > 0);
            int alpha = (e.deadT > 0 && e.deadT < 12) ? ((e.deadT * 31) / 12) : 31;
            drawSprite(gid, rx + ox, e.y + oy + bobY + sy, ew, eh, e.facingRight,
                       255, fl ? 110 : 255, fl ? 110 : 255, alpha, 10 + (i & 3), 1.25f);

            // Moving Parts on Enemy Vehicles!
            if (e.deadT == 0) {
                if (e.kind == EK_VEHICLE || e.kind == EK_JEEP) {
                    float wAng = -e.x * 7.5f;
                    drawSpriteRot(GFX_PART_HT_WHEEL, rx + 16.0f, e.y + 22.0f + sy, 18.0f, 18.0f, wAng, false, 255, 255, 255, 31, 13, 1.30f);
                    if (e.kind == EK_VEHICLE) {
                        float aimDeg = clampf((py - e.y) * 0.25f, -22.0f, 16.0f);
                        drawSpriteRot(GFX_PART_HT_GUN, rx + 24.0f, e.y - 2.0f + sy, 24.0f, 20.0f, aimDeg, e.facingRight, 255, 255, 255, 31, 13, 1.32f);
                    }
                } else if (e.kind == EK_CHOPPER) {
                    GfxId rId = (GfxId)(GFX_PART_ROTOR_0 + ((tick >> 1) & 1));
                    drawSprite(rId, rx + 4.0f, e.y - 10.0f + sy, 48.0f, 16.0f, false, 255, 255, 255, 29, 13, 1.32f);
                }
            }
        }

        // Layer 7: Rideable Metal Slug Mount (SV-001 Tank / Camel Slug / Slug Flyer!) & Hero Marco (24f!)
        if (tank.active) {
            float rx = tank.x - cX;
            if (rx > -74.0f && rx < SCR_W + 16.0f) {
                bool fl = (tank.flashT > 0);
                if (tank.type == SLUG_TANK) {
                    GfxId tId = (GfxId)(GFX_SLUG_TANK_0 + ((tank.animT >> 2) & 3));
                    if (tank.recoilT > 6)      tId = GFX_SLUG_TANK_FIRE;
                    else if (tank.chargeT > 0) tId = GFX_SLUG_TANK_CHARGE;
                    else if (tank.y < GROUND_Y - 54.0f) tId = GFX_SLUG_TANK_JUMP;
                    else if (tank.landT > 0)   tId = GFX_SLUG_TANK_LAND;

                    drawSprite(tId, rx - 2.0f, tank.y - 6.0f + sy, 68.0f, 64.0f,
                               !tank.facingRight, 255, fl ? 130 : 255, fl ? 130 : 255, 31, 14, 1.40f);
                    float twAng = tank.x * 8.0f;
                    drawSpriteRot(GFX_PART_TANK_WHEEL, rx + 16.0f, tank.y + 44.0f + sy, 14.0f, 14.0f, twAng, false, 255, 255, 255, 31, 14, 1.44f);
                    drawSpriteRot(GFX_PART_TANK_WHEEL, rx + 48.0f, tank.y + 44.0f + sy, 14.0f, 14.0f, twAng, false, 255, 255, 255, 31, 14, 1.44f);
                    float vDeg = (tank.occupied && aimingUp) ? (tank.facingRight ? -48.0f : 48.0f)
                               : (tank.occupied && tank.fireCd > 0 ? fastSin((float)tick * 1.4f) * 6.0f : 0.0f);
                    float vxOff = tank.facingRight ? 24.0f : 40.0f;
                    drawSpriteRot(GFX_PART_TANK_VULCAN, rx + vxOff, tank.y + 20.0f + sy, 24.0f, 24.0f, vDeg,
                                  !tank.facingRight, 255, 255, 255, 31, 15, 1.46f);
                } else if (tank.type == SLUG_CAMEL) {
                    float cb = (tank.occupied && fabsf(vx) > 0.1f) ? (fastSin((float)tick * 0.45f) * 3.0f) : 0.0f;
                    drawSprite(GFX_SLUG_CAMEL, rx - 2.0f, tank.y - 8.0f + cb + sy, 66.0f, 64.0f,
                               !tank.facingRight, 255, fl ? 130 : 255, fl ? 130 : 255, 31, 14, 1.40f);
                    float vDeg = (tank.occupied && aimingUp) ? (tank.facingRight ? -42.0f : 42.0f) : 0.0f;
                    drawSpriteRot(GFX_PART_TANK_VULCAN, rx + (tank.facingRight ? 30.0f : 34.0f), tank.y + 22.0f + cb + sy,
                                  22.0f, 22.0f, vDeg, !tank.facingRight, 255, 255, 255, 31, 15, 1.46f);
                } else { // SLUG_FLYER VTOL Jet!
                    float fb = fastSin((float)tick * 0.18f) * 2.5f;
                    drawSprite(GFX_SLUG_FLYER, rx - 2.0f, tank.y - 4.0f + fb + sy, 68.0f, 56.0f,
                               !tank.facingRight, 255, fl ? 130 : 255, fl ? 130 : 255, 31, 14, 1.40f);
                    if (tank.occupied) {
                        float jx = rx + (tank.facingRight ? -10.0f : 60.0f);
                        drawSprite(GFX_PART_JET_FLAME_0, jx, tank.y + 18.0f + fb + sy, 22.0f, 16.0f,
                                   tank.facingRight, 255, 255, 255, 30, 15, 1.38f);
                    }
                }
                if (!tank.occupied && (((int)menuScroll >> 3) & 1) == 0 && fabsf(px - tank.x) < 96.0f) {
                    drawTextTop(rx + 8.0f, tank.y - 12.0f, "L:ENTER!", 255, 232, 92, 1.0f, 2.8f);
                }
            }
        }
        if (!(tank.active && tank.occupied) && ((invulnT & 4) == 0)) {
            GfxId hId = (GfxId)(GFX_HERO_IDLE_0 + ((tick >> 4) & 1));
            if (state == ST_MISSION_CLEAR || state == ST_ALL_CLEAR)
                                       hId = (GfxId)(GFX_HERO_VICTORY_0 + ((tick >> 4) & 1));
            else if (hurtAnimT > 0)    hId = (hurtAnimT > 9) ? GFX_HERO_HURT_0 : GFX_HERO_HURT_1;
            else if (knifeT > 0)       hId = GFX_HERO_KNIFE;
            else if (grenThrowT > 0)   hId = (grenThrowT > 8) ? GFX_HERO_GRENADE_0 : GFX_HERO_GRENADE_1;
            else if (!onGround)        hId = (vy < 0.0f) ? GFX_HERO_JUMP : GFX_HERO_FALL;
            else if (crouching)        hId = GFX_HERO_CROUCH;
            else if (aimingUp && fabsf(vx) > 0.2f)
                                       hId = (shootAnimT > 0) ? GFX_HERO_DIAG_UP_1 : GFX_HERO_DIAG_UP_0;
            else if (aimingUp)         hId = (shootAnimT > 0) ? GFX_HERO_UP_1 : GFX_HERO_UP_0;
            else if (fabsf(vx) > 0.2f) hId = (GfxId)(GFX_HERO_RUN_0 + ((runAnim >> 2) & 7));

            float hbFlap = fastSin((float)tick * 0.35f) * (fabsf(vx) > 0.2f ? 14.0f : 6.0f) + vy * 2.5f;
            float hbX = px - cX + (facingRight ? 4.0f : 26.0f);
            float hbY = py + (crouching ? 8.0f : 1.0f) + sy;
            drawSpriteRot(GFX_PART_HEADBAND_TAIL, hbX, hbY, 16.0f, 14.0f, facingRight ? hbFlap : -hbFlap,
                          !facingRight, 255, 255, 255, 31, 14, 1.47f);
            drawSprite(hId, px - cX - 5.0f, py - 10.0f + sy, 42.0f, 42.0f, !facingRight, 255, 255, 255, 31, 15, 1.50f);
            if (shootAnimT > 6 && !aimingUp && knifeT == 0) {
                float mx = px - cX + (facingRight ? 32.0f : -14.0f);
                float my = py + (crouching ? 10.0f : 4.0f) + sy;
                drawSprite(GFX_VFX_MUZZLE, mx, my, 18.0f, 18.0f, !facingRight, 255, 255, 255, 30, 19, 1.65f);
            }
        }

        // Layer 8: Projectiles, 8-Frame Explosions & Physics Debris!
        for (int i = 0; i < MAX_BULLETS; ++i) {
            if (!bullets[i].active) continue;
            float rx = bullets[i].x - cX;
            if (rx < -24.0f || rx > SCR_W + 24.0f) continue;
            GfxId bid = GFX_PROJ_BULLET;
            float bw = 18.0f, bh = 12.0f;
            if (bullets[i].kind == 1)      { bid = GFX_PROJ_ROCKET;  bw = 22.0f; bh = 16.0f; }
            else if (bullets[i].kind == 2) { bid = GFX_PROJ_FLAME;   bw = 22.0f; bh = 18.0f; }
            else if (bullets[i].kind == 3) { bid = GFX_PROJ_GRENADE; bw = 16.0f; bh = 16.0f; }
            else if (bullets[i].kind == 4) { bid = GFX_PROJ_SHOTGUN; bw = 36.0f; bh = 22.0f; }
            else if (bullets[i].kind == 5) { bid = GFX_PROJ_ENEMY;   bw = 16.0f; bh = 16.0f; }
            drawSprite(bid, rx - bw * 0.5f, bullets[i].y - bh * 0.5f + sy, bw, bh, bullets[i].flip, 255, 255, 255, 30, 16 + (i & 3), 1.70f);
        }
        for (int i = 0; i < MAX_EXPS; ++i) {
            if (!exps[i].active) continue;
            float rx = exps[i].x - cX - exps[i].size * 0.5f;
            float ry = exps[i].y - exps[i].size * 0.5f + sy;
            GfxId xid = exps[i].isSpark ? GFX_VFX_SPARK : (GfxId)(GFX_VFX_EXP_0 + clampi(exps[i].frame, 0, 7));
            drawSprite(xid, rx, ry, exps[i].size, exps[i].size, false, 255, 255, 255, 30, 20 + (i & 3), 2.10f);
        }
        for (int i = 0; i < MAX_MPROPS; ++i) {
            if (!mprops[i].active) continue;
            const MovingProp& mp = mprops[i];
            float rx = mp.x - cX;
            if (rx < -42.0f || rx > SCR_W + 42.0f) continue;
            GfxId pid = GFX_PART_SHELL_CASING;
            if (mp.kind == 1)      pid = (mp.life < mp.maxLife / 2) ? GFX_PART_SMOKE_RING_1 : GFX_PART_SMOKE_RING_0;
            else if (mp.kind == 2) pid = GFX_PART_COFFEE_MUG;
            else if (mp.kind == 3) pid = GFX_PART_DEBRIS_WOOD;
            else if (mp.kind == 4) pid = GFX_PART_DEBRIS_METAL;
            else if (mp.kind == 5) pid = GFX_PART_GENERAL_CHUTE;
            int alpha = (mp.life < 14) ? clampi((mp.life * 31) / 14, 4, 31) : 31;
            drawSpriteRot(pid, rx, mp.y + sy, mp.size, mp.size, mp.rot, false, 255, 255, 255, alpha, 22 + (i & 3), 2.15f);
        }

        // Layer 9: Compact Top Arcade Status Strip + Callout Banner
        drawQuadColor(0.0f, 0.0f, 256.0f, 13.0f, 8, 16, 26, 23, 25, 2.80f);
        char hudL[48], hudR[32];
        if (weapon == WP_PISTOL) {
            std::snprintf(hudL, sizeof(hudL), "1P:%06d  [P]:INF  G:%02d", score, grenades);
        } else {
            std::snprintf(hudL, sizeof(hudL), "1P:%06d  [%s]:%03d  G:%02d", score, WEAPON_SHORT[weapon], ammo, grenades);
        }
        std::snprintf(hudR, sizeof(hudR), "HP:%d/%d  X%d", hp, maxHp, lives);
        drawTextTop(5.0f, 4.0f, hudL, 255, 232, 110, 1.0f, 3.10f);
        drawTextTop(182.0f, 4.0f, hudR, hp <= 1 ? 255 : 110, hp <= 1 ? 95 : 245, hp <= 1 ? 95 : 185, 1.0f, 3.10f);

        if (bannerT > 0) {
            drawQuadColor(20.0f, 22.0f, 216.0f, 16.0f, 12, 22, 36, 26, 26, 2.95f);
            int tl = (int)std::strlen(bannerText);
            float tx = 128.0f - (float)(tl * 2);
            drawTextTop(tx, 27.0f, bannerText, 255, 224, 86, 1.0f, 3.20f);
        }

        if (state == ST_PAUSE || state == ST_MISSION_CLEAR || state == ST_GAME_OVER || state == ST_ALL_CLEAR) {
            drawQuadColor(28.0f, 58.0f, 200.0f, 70.0f, 8, 16, 28, 29, 27, 3.00f);
            const char* ttl = (state == ST_PAUSE) ? "MISSION PAUSED"
                            : (state == ST_MISSION_CLEAR) ? "MISSION COMPLETE!"
                            : (state == ST_ALL_CLEAR) ? "ALL MISSIONS CLEARED!"
                            : "MISSION FAILED";
            drawTextTop(54.0f, 72.0f, ttl, 255, state == ST_GAME_OVER ? 95 : 230, state == ST_GAME_OVER ? 95 : 90, 1.4f, 3.25f);
            char sub[44];
            std::snprintf(sub, sizeof(sub), "SCORE:%d   POWS:%d", score, powsRescued);
            drawTextTop(66.0f, 94.0f, sub, 195, 235, 255, 1.0f, 3.25f);
            drawTextTop(48.0f, 110.0f,
                        state == ST_PAUSE ? "START:RESUME   B:MAIN MENU" : "PRESS A OR TAP BOTTOM SCREEN",
                        120, 240, 185, 1.0f, 3.25f);
        }
    }

    // =========================================================================
    // BOTTOM TOUCH SCREEN 2D TACTICAL CONSOLE & MENUS
    // =========================================================================
    void renderBottomSub2D() {
        fillRect(fbSub, 0, 0, SCR_W, SCR_H, rgb8(8, 16, 28));
        drawRect(fbSub, 2, 2, SCR_W - 4, SCR_H - 4, rgb8(48, 112, 162));

        if (state == ST_MENU) {
            fillRect(fbSub, 3, 3, SCR_W - 6, 18, rgb8(14, 34, 56));
            drawTextSub(34, 9, "METAL SLUG DS - COMMAND MENU", rgb8(255, 222, 92));

            const char* items[5] = {
                "MISSION 1: JUNGLE OUTPOST",
                "MISSION 2: DESERT CONVOY",
                "MISSION 3: STEEL FORTRESS",
                "DIFFICULTY",
                "AUDIO + MUSIC"
            };
            for (int i = 0; i < 5; ++i) {
                int y = 27 + i * 27;
                bool sel = (menuSel == i);
                bool locked = (i == 1 && gSave.unlockedMission < 2) || (i == 2 && gSave.unlockedMission < 3);
                fillRect(fbSub, 12, y, 232, 22, sel ? rgb8(24, 62, 94) : rgb8(12, 28, 46));
                drawRect(fbSub, 12, y, 232, 22, sel ? rgb8(255, 214, 82) : rgb8(42, 86, 122));
                if (sel) drawTextSub(18, y + 8, ">", rgb8(255, 224, 86));
                drawTextSub(26, y + 8, items[i], locked ? rgb8(120, 130, 145) : (sel ? rgb8(255, 255, 255) : rgb8(195, 228, 248)));
                if (i < 3) {
                    drawTextSub(198, y + 8, locked ? "LOCKED" : "DEPLOY", locked ? rgb8(210, 95, 95) : rgb8(90, 245, 175));
                } else if (i == 3) {
                    drawTextSub(198, y + 8, DIFF_LABEL[gSave.difficulty % 3], rgb8(255, 212, 96));
                } else {
                    drawTextSub(202, y + 8, gAudioOn ? "ON" : "MUTE", gAudioOn ? rgb8(90, 245, 175) : rgb8(245, 105, 105));
                }
            }

            char st[56];
            // Cast int32_t to int explicitly so ARM 32-bit GCC produces ZERO -Wformat warnings!
            std::snprintf(st, sizeof(st), "BEST:%06d  POWS:%d  SAVE:%s",
                          (int)gSave.bestScore, (int)gSave.totalPows, gFatOk ? "SD" : "RAM");
            fillRect(fbSub, 8, 166, 240, 20, rgb8(12, 24, 40));
            drawTextSub(14, 170, st, rgb8(135, 226, 255));
            drawTextSub(14, 179, "Y/B:FIRE  A:JUMP  X/R:GRENADE  L:SLUG", rgb8(195, 215, 232));
            return;
        }

        fillRect(fbSub, 4, 4, SCR_W - 8, 14, rgb8(14, 34, 56));
        char hdr[48];
        std::snprintf(hdr, sizeof(hdr), "M%d: %s  (%s)", mission + 1, MISSION_NAME[mission], DIFF_LABEL[gSave.difficulty % 3]);
        drawTextSub(10, 8, hdr, rgb8(255, 224, 92));

        // 1. Live Tactical Mission Radar Strip
        fillRect(fbSub, 8, 22, 240, 32, rgb8(6, 28, 26));
        drawRect(fbSub, 8, 22, 240, 32, rgb8(48, 224, 168));
        drawTextSub(12, 25, "LIVE WARZONE RADAR", rgb8(82, 242, 185));
        fillRect(fbSub, 12, 46, 232, 2, rgb8(32, 118, 92));
        auto mapX = [](float wx) -> int { return 12 + (int)(clampf(wx / WORLD_W, 0.0f, 1.0f) * 228.0f); };
        for (int i = 0; i < MAX_STRUCTS; ++i)
            if (structs[i].active && structs[i].hp > 0) fillRect(fbSub, mapX(structs[i].x), 38, 3, 8, rgb8(190, 152, 92));
        for (int i = 0; i < MAX_POWS; ++i)
            if (pows[i].active && !pows[i].freed) fillRect(fbSub, mapX(pows[i].x), 40, 3, 6, rgb8(80, 230, 255));
        for (int i = 0; i < MAX_ENEMIES; ++i)
            if (enemies[i].active && enemies[i].deadT == 0) fillRect(fbSub, mapX(enemies[i].x), 39, 3, 7, rgb8(255, 78, 86));
        if (tank.active) fillRect(fbSub, mapX(tank.x), 37, 5, 9, rgb8(255, 224, 72));
        fillRect(fbSub, mapX(px), 35, 4, 11, rgb8(95, 255, 165));
        if (boss.active && !boss.defeated) fillRect(fbSub, 234, 32, 8, 14, rgb8(255, 58, 72));

        // 2. Combat Telemetry & Boss Status
        fillRect(fbSub, 8, 60, 118, 74, rgb8(12, 26, 44));
        drawRect(fbSub, 8, 60, 118, 74, rgb8(48, 108, 152));
        char ln[36];
        std::snprintf(ln, sizeof(ln), "WEAPON: %s", WEAPON_SHORT[weapon]);
        drawTextSub(14, 66, ln, rgb8(255, 224, 96));
        if (weapon == WP_PISTOL) drawTextSub(14, 77, "AMMO  : INF", rgb8(165, 232, 255));
        else { std::snprintf(ln, sizeof(ln), "AMMO  : %d", ammo); drawTextSub(14, 77, ln, rgb8(165, 232, 255)); }
        std::snprintf(ln, sizeof(ln), "GREN  : %d", grenades);
        drawTextSub(14, 88, ln, rgb8(115, 245, 175));
        std::snprintf(ln, sizeof(ln), "SLUG  : %s", tank.active ? (tank.occupied ? "MOUNTED!" : "READY") : "LOST");
        drawTextSub(14, 99, ln, tank.active ? rgb8(255, 212, 86) : rgb8(165, 95, 95));
        std::snprintf(ln, sizeof(ln), "POWS  : %d / %d", powsRescued, MAX_POWS);
        drawTextSub(14, 110, ln, rgb8(120, 232, 255));
        std::snprintf(ln, sizeof(ln), "KILLS : %d", enemiesKilled);
        drawTextSub(14, 121, ln, rgb8(230, 240, 250));

        fillRect(fbSub, 130, 60, 118, 74, rgb8(12, 26, 44));
        drawRect(fbSub, 130, 60, 118, 74, boss.active ? rgb8(245, 86, 86) : rgb8(48, 108, 152));
        if (boss.active) {
            drawTextSub(136, 66, BOSS_NAME[mission], rgb8(255, 110, 110));
            const char* pnm[3] = { "CORE", "TURRET", "POD" };
            for (int p = 0; p < 3; ++p) {
                int by = 80 + p * 17;
                drawTextSub(136, by, pnm[p], boss.parts[p].alive ? rgb8(240, 245, 255) : rgb8(115, 120, 130));
                fillRect(fbSub, 168, by, 72, 7, rgb8(24, 18, 22));
                drawRect(fbSub, 168, by, 72, 7, rgb8(96, 64, 72));
                if (boss.parts[p].alive && boss.parts[p].maxHp > 0) {
                    int w = (boss.parts[p].hp * 70) / boss.parts[p].maxHp;
                    fillRect(fbSub, 169, by + 1, w, 5, p == 0 ? rgb8(255, 82, 62) : rgb8(255, 192, 62));
                }
            }
        } else {
            drawTextSub(136, 66, "HERO ARMOR:", rgb8(115, 245, 175));
            for (int h = 0; h < maxHp; ++h) {
                fillRect(fbSub, 136 + h * 16, 76, 13, 8, h < hp ? rgb8(72, 242, 162) : rgb8(28, 42, 56));
                drawRect(fbSub, 136 + h * 16, 76, 13, 8, rgb8(140, 225, 250));
            }
            if (tank.active) {
                drawTextSub(136, 90, SLUG_LABEL[tank.type], rgb8(255, 224, 96));
                for (int h = 0; h < tank.maxHp; ++h) {
                    fillRect(fbSub, 136 + h * 20, 100, 17, 8, h < tank.hp ? rgb8(255, 192, 52) : rgb8(34, 34, 42));
                    drawRect(fbSub, 136 + h * 20, 100, 17, 8, rgb8(230, 186, 86));
                }
            }
            drawTextSub(136, 114, "UP+FIRE: AIM UP", rgb8(175, 215, 240));
            drawTextSub(136, 123, "CLOSE: AUTO KNIFE", rgb8(255, 218, 112));
        }

        // 3. Large Thumb-Friendly Touch Action Buttons
        struct Btn { int x, w; const char* lbl; u16 bg, rim; };
        Btn btns[4] = {
            {   8, 56, "GRENADE", rgb8(56, 36, 22),  rgb8(255, 178, 72) },
            {  68, 56, "SLUG",    rgb8(24, 52, 74),  rgb8(112, 224, 255) },
            { 128, 56, gAudioOn ? "SFX:ON" : "SFX:OFF", rgb8(22, 48, 42), rgb8(82, 238, 172) },
            { 188, 60, "PAUSE",   rgb8(48, 24, 38),  rgb8(245, 110, 132) }
        };
        for (int i = 0; i < 4; ++i) {
            fillRect(fbSub, btns[i].x, 142, btns[i].w, 42, btns[i].bg);
            drawRect(fbSub, btns[i].x, 142, btns[i].w, 42, btns[i].rim);
            int tl = (int)std::strlen(btns[i].lbl);
            drawTextSub(btns[i].x + (btns[i].w - tl * 4) / 2, 160, btns[i].lbl, rgb8(245, 250, 255));
        }
    }
};

static MetalSlugGame G;

int main() {
    lcdMainOnTop();
    videoSetMode(MODE_0_3D);
    videoSetModeSub(MODE_5_2D);

    vramSetBankA(VRAM_A_TEXTURE_SLOT0);
    vramSetBankB(VRAM_B_TEXTURE_SLOT1);
    vramSetBankD(VRAM_D_TEXTURE_SLOT2);
    vramSetBankE(VRAM_E_TEX_PALETTE);
    vramSetBankC(VRAM_C_SUB_BG);

    int bgSub = bgInitSub(3, BgType_Bmp16, BgSize_B16_256x256, 0, 0);
    u16* vramSub = bgGetGfxPtr(bgSub);

    glInit();
    glEnable(GL_TEXTURE_2D | GL_BLEND | GL_ANTIALIAS);
    glClearColor(2, 4, 8, 31);
    glClearPolyID(63);
    glClearDepth(GL_MAX_DEPTH);
    glViewport(0, 0, 255, 191);

    initTrig();
    soundEnable();
    swiWaitForVBlank();
    initSave();
    initNitroAssets();
    loadMissionVRAM(-1); // Load Title Menu VRAM (Logo + Jungle Panorama + Demo Sprites!)
    setBgm(SFX_BGM_MISSION);

    touchPosition touch;
    bool prevTouch = false;
    uint32_t frameNum = 0;

    while (1) {
        scanKeys();
        u32 kd = keysDown();
        u32 kh = keysHeld();

        bool newTap = false;
        int tx = 0, ty = 0;
        if (kh & KEY_TOUCH) {
            touchRead(&touch);
            if (touch.px != 0 || touch.py != 0) {
                if (!prevTouch) { newTap = true; tx = touch.px; ty = touch.py; }
                prevTouch = true;
            }
        } else prevTouch = false;

        if (G.state == ST_MENU) {
            G.menuScroll += 1.15f;
            G.tick++;
            if (kd & KEY_UP)   { G.menuSel = (G.menuSel + 4) % 5; playSfx(SFX_SFX_JUMP, 74); }
            if (kd & KEY_DOWN) { G.menuSel = (G.menuSel + 1) % 5; playSfx(SFX_SFX_JUMP, 74); }
            auto activateMenu = [&](int idx) {
                if (idx < 3) {
                    if (idx + 1 <= gSave.unlockedMission) {
                        playSfx(SFX_SFX_PICKUP, 108);
                        G.startMission(idx, false);
                    } else {
                        playSfx(SFX_SFX_HIT, 82);
                    }
                } else if (idx == 3) {
                    gSave.difficulty = (uint8_t)((gSave.difficulty + 1) % 3);
                    writeSave();
                    playSfx(SFX_SFX_JUMP, 82);
                } else if (idx == 4) {
                    gAudioOn = !gAudioOn;
                    writeSave();
                    setBgm(gAudioOn ? SFX_BGM_MISSION : SFX_NONE);
                }
            };
            if (kd & (KEY_A | KEY_START)) activateMenu(G.menuSel);
            if (newTap && tx >= 12 && tx <= 244) {
                for (int i = 0; i < 5; ++i) {
                    int y = 27 + i * 27;
                    if (ty >= y && ty <= y + 22) { G.menuSel = i; activateMenu(i); break; }
                }
            }
        } else if (G.state == ST_PLAYING) {
            bool tGren = false, tSlug = false, tSwap = false;
            if (newTap && ty >= 140 && ty <= 186) {
                if (tx >= 8 && tx <= 64) tGren = true;
                else if (tx >= 68 && tx <= 124) tSlug = true;
                else if (tx >= 128 && tx <= 184) {
                    gAudioOn = !gAudioOn; writeSave();
                    setBgm(gAudioOn ? (G.boss.triggered ? SFX_BGM_BOSS : SFX_BGM_MISSION) : SFX_NONE);
                } else if (tx >= 188 && tx <= 248) {
                    G.state = ST_PAUSE; playSfx(SFX_SFX_JUMP, 80);
                }
            }
            if (kd & KEY_START) { G.state = ST_PAUSE; playSfx(SFX_SFX_JUMP, 80); }
            else {
                G.menuScroll += 1.0f;
                G.stepPlaying(kd, kh, tGren, tSlug, tSwap);
            }
        } else if (G.state == ST_PAUSE) {
            if (kd & (KEY_START | KEY_A)) { G.state = ST_PLAYING; playSfx(SFX_SFX_JUMP, 80); }
            else if (kd & KEY_B) { G.state = ST_MENU; loadMissionVRAM(-1); setBgm(SFX_BGM_MISSION); }
            else if (newTap) {
                if (ty >= 140 && tx >= 188) G.state = ST_PLAYING;
                else if (ty >= 140 && tx >= 128 && tx <= 184) { gAudioOn = !gAudioOn; writeSave(); }
            }
        } else {
            if (G.stateTimer > 0) G.stateTimer--;
            else if ((kd & (KEY_A | KEY_START)) || newTap) {
                if (G.state == ST_MISSION_CLEAR) {
                    G.startMission(G.mission + 1, true);
                } else {
                    G.state = ST_MENU;
                    loadMissionVRAM(-1);
                    setBgm(SFX_BGM_MISSION);
                }
            }
        }

        G.renderTopScreen3D();
        bool doSub = ((frameNum & 1u) == 0u) || (kd != 0) || newTap;
        if (doSub) {
            G.renderBottomSub2D();
            DC_FlushRange(fbSub, sizeof(fbSub));
        }
        glFlush(GL_TRANS_MANUALSORT);
        swiWaitForVBlank();
        if (doSub) dmaCopy(fbSub, vramSub, sizeof(fbSub));
        frameNum++;
    }
    return 0;
}
