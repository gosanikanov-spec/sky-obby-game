// Creative building: a floating island of blocks you can break, place and fly around.
// Blocks live in a fixed grid; each 16 x 16 column of the grid is one mesh of only the
// faces that can be seen, with softer shading in the corners where blocks meet.
#pragma once
#include "raylib.h"
#include "raymath.h"
#include <vector>
#include <cstdio>
#include <cstring>
#include <cmath>
#include <string>
#include <algorithm>

namespace vox {

enum Block : unsigned char { AIR, GRASS, DIRT, STONE, PLANKS, LOG, BRICK, SAND, LEAVES, GLASS, LAMP, BLOCK_COUNT };
static const char* NAMES[BLOCK_COUNT] = {"Air", "Grass", "Dirt", "Stone", "Planks", "Log", "Bricks", "Sand", "Leaves", "Glass", "Lamp"};
static const Color SWATCH[BLOCK_COUNT] = {{0, 0, 0, 0}, {96, 160, 60, 255}, {134, 96, 62, 255}, {128, 128, 132, 255}, {170, 128, 76, 255},
                                          {110, 80, 48, 255}, {160, 70, 56, 255}, {222, 208, 150, 255}, {60, 120, 40, 255},
                                          {200, 230, 240, 255}, {255, 220, 140, 255}};

const int NX = 64, NY = 48, NZ = 64, CH = 16;
static const Vector3 ORIGIN = {-32, -12, -476};   // world position of block (0, 0, 0)'s corner
static unsigned char grid[NX][NY][NZ];
struct Chunk { Model model{}; bool has = false, dirty = true; };
static Chunk chunks[NX / CH][NZ / CH];
static bool changed = false;
static bool shared = false;   // online: everyone's world, not saved to this computer

inline bool In(int x, int y, int z) { return x >= 0 && y >= 0 && z >= 0 && x < NX && y < NY && z < NZ; }
inline unsigned char Get(int x, int y, int z) { return In(x, y, z) ? grid[x][y][z] : AIR; }
inline bool Solid(int x, int y, int z) { return Get(x, y, z) != AIR; }
inline Vector3 Corner(int x, int y, int z) { return {ORIGIN.x + x, ORIGIN.y + y, ORIGIN.z + z}; }
inline void Cell(Vector3 p, int& x, int& y, int& z) { x = (int)floorf(p.x - ORIGIN.x); y = (int)floorf(p.y - ORIGIN.y); z = (int)floorf(p.z - ORIGIN.z); }

static void MarkDirty(int x, int z) {
    for (int dx = -1; dx <= 1; dx++)
        for (int dz = -1; dz <= 1; dz++) {   // neighbours too: their faces and corner shading may change
            int cx = (x + dx) / CH, cz = (z + dz) / CH;
            if (x + dx >= 0 && z + dz >= 0 && cx < NX / CH && cz < NZ / CH) chunks[cx][cz].dirty = true;
        }
}
static void Set(int x, int y, int z, unsigned char b) {
    if (!In(x, y, z)) return;
    grid[x][y][z] = b;
    MarkDirty(x, z);
    changed = true;
}

// The starting island: grassy hills over dirt, stone tapering away underneath, a few trees.
static float Hash(int x, int z) { unsigned h = (unsigned)x * 374761393u + (unsigned)z * 668265263u; h = (h ^ (h >> 13)) * 1274126177u; return (h & 0xffff) / 65535.0f; }
static float Smooth(float x, float z) {
    int ix = (int)floorf(x), iz = (int)floorf(z);
    float fx = x - ix, fz = z - iz;
    fx = fx * fx * (3 - 2 * fx); fz = fz * fz * (3 - 2 * fz);
    float a = Hash(ix, iz), b = Hash(ix + 1, iz), c = Hash(ix, iz + 1), d = Hash(ix + 1, iz + 1);
    return a + (b - a) * fx + (c - a) * fz + (a - b - c + d) * fx * fz;
}
static void Generate() {
    memset(grid, 0, sizeof grid);
    float cx = NX / 2.0f, cz = NZ / 2.0f, R = 27;
    for (int x = 0; x < NX; x++)
        for (int z = 0; z < NZ; z++) {
            float r = sqrtf((x - cx) * (x - cx) + (z - cz) * (z - cz)) + (Smooth(x * 0.15f, z * 0.15f) - 0.5f) * 6;
            if (r > R) continue;
            int top = 18 + (int)roundf((Smooth(x * 0.08f + 3, z * 0.08f) - 0.5f) * 5);
            int bottom = top - 3 - (int)(16 * powf(1 - r / R, 0.6f) + Smooth(x * 0.3f, z * 0.3f) * 3);
            for (int y = std::max(bottom, 0); y <= top; y++)
                grid[x][y][z] = y == top ? (r > R - 2.5f ? SAND : GRASS) : y > top - 3 ? DIRT : STONE;
        }
    int trees[4][2] = {{20, 22}, {42, 26}, {26, 42}, {40, 44}};
    for (auto& t : trees) {
        int x = t[0], z = t[1], y = 0;
        while (y < NY - 1 && grid[x][y + 1][z] != AIR) y++;
        if (grid[x][y][z] != GRASS) continue;
        for (int k = 1; k <= 5; k++) grid[x][y + k][z] = LOG;
        for (int dx = -2; dx <= 2; dx++)
            for (int dy = 3; dy <= 6; dy++)
                for (int dz = -2; dz <= 2; dz++)
                    if (abs(dx) + abs(dz) + (dy > 5 ? 2 : 0) <= 3 && In(x + dx, y + dy, z + dz) && grid[x + dx][y + dy][z + dz] == AIR)
                        grid[x + dx][y + dy][z + dz] = LEAVES;
    }
    for (auto& row : chunks) for (auto& c : row) c.dirty = true;
}

// Mesh one chunk: every block face next to air becomes a quad. Colour carries the block
// type (r), which face it is (g: 0 top, 1 side, 2 bottom) and how open the corner is (a).
static void BuildChunk(int cx, int cz, Shader shader) {
    std::vector<float> v, n;
    std::vector<unsigned char> c;
    std::vector<unsigned short> idx;
    static const int F[6][3] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};
    for (int x = cx * CH; x < (cx + 1) * CH && x < NX; x++)
        for (int y = 0; y < NY; y++)
            for (int z = cz * CH; z < (cz + 1) * CH && z < NZ; z++) {
                unsigned char b = grid[x][y][z];
                if (b == AIR) continue;
                for (int f = 0; f < 6; f++) {
                    int nx = x + F[f][0], ny = y + F[f][1], nz = z + F[f][2];
                    if (Solid(nx, ny, nz)) continue;
                    if (v.size() / 3 + 4 > 65535) break;
                    // the face's two in-plane axes
                    int ax = f < 2 ? 1 : 0, ay = f < 2 ? 2 : (f < 4 ? 2 : 1);
                    int d[3] = {F[f][0], F[f][1], F[f][2]};
                    int base = (int)v.size() / 3;
                    for (int k = 0; k < 4; k++) {
                        int su = (k == 1 || k == 2) ? 1 : 0, sv = (k >= 2) ? 1 : 0;
                        float p[3] = {(float)x, (float)y, (float)z};
                        if (d[0] + d[1] + d[2] > 0) p[f / 2] += 1;   // + faces sit on the far side
                        p[ax] += su; p[ay] += sv;
                        // corner shading: the two side neighbours and the diagonal one, in front of the face
                        int o[3] = {nx, ny, nz};
                        int s1[3] = {o[0], o[1], o[2]}, s2[3] = {o[0], o[1], o[2]}, cr[3] = {o[0], o[1], o[2]};
                        s1[ax] += su ? 1 : -1; s2[ay] += sv ? 1 : -1; cr[ax] += su ? 1 : -1; cr[ay] += sv ? 1 : -1;
                        int a1 = Solid(s1[0], s1[1], s1[2]), a2 = Solid(s2[0], s2[1], s2[2]), a3 = Solid(cr[0], cr[1], cr[2]);
                        int open = (a1 && a2) ? 0 : 3 - (a1 + a2 + a3);
                        v.insert(v.end(), {ORIGIN.x + p[0], ORIGIN.y + p[1], ORIGIN.z + p[2]});
                        n.insert(n.end(), {(float)d[0], (float)d[1], (float)d[2]});
                        c.insert(c.end(), {(unsigned char)(b * 16), (unsigned char)((f == 2 ? 0 : f == 3 ? 2 : 1) * 40), 0, (unsigned char)(140 + open * 38)});
                    }
                    // wind the quad so it faces outward
                    bool flip = (f == 1 || f == 2 || f == 5);   // the quad's natural normal is the in-plane axes' cross product
                    unsigned short q[6] = {(unsigned short)base, (unsigned short)(base + 1), (unsigned short)(base + 2),
                                           (unsigned short)base, (unsigned short)(base + 2), (unsigned short)(base + 3)};
                    if (flip) { std::swap(q[1], q[2]); std::swap(q[4], q[5]); }
                    idx.insert(idx.end(), q, q + 6);
                }
            }
    Chunk& ch = chunks[cx][cz];
    if (ch.has) { UnloadMesh(ch.model.meshes[0]); ch.has = false; }
    ch.dirty = false;
    if (idx.empty()) return;
    Mesh m = {};
    m.vertexCount = (int)v.size() / 3;
    m.triangleCount = (int)idx.size() / 3;
    m.vertices = (float*)MemAlloc(v.size() * sizeof(float));
    m.normals = (float*)MemAlloc(n.size() * sizeof(float));
    m.colors = (unsigned char*)MemAlloc(c.size());
    m.indices = (unsigned short*)MemAlloc(idx.size() * sizeof(unsigned short));
    memcpy(m.vertices, v.data(), v.size() * sizeof(float));
    memcpy(m.normals, n.data(), n.size() * sizeof(float));
    memcpy(m.colors, c.data(), c.size());
    memcpy(m.indices, idx.data(), idx.size() * sizeof(unsigned short));
    UploadMesh(&m, false);
    if (!ch.model.meshCount) ch.model = LoadModelFromMesh(m);   // first time: a model to hold the mesh
    else ch.model.meshes[0] = m;
    ch.model.materials[0].shader = shader;
    ch.has = true;
}

static void RebuildDirty(Shader shader) {
    for (int cx = 0; cx < NX / CH; cx++)
        for (int cz = 0; cz < NZ / CH; cz++)
            if (chunks[cx][cz].dirty) BuildChunk(cx, cz, shader);
}

// Walk the grid along a ray to the first block within reach: the block, and the empty cell before it.
static bool Raycast(Vector3 from, Vector3 dir, float reach, int hit[3], int before[3]) {
    int x, y, z;
    Cell(from, x, y, z);
    int px = x, py = y, pz = z;
    int sx = dir.x > 0 ? 1 : -1, sy = dir.y > 0 ? 1 : -1, sz = dir.z > 0 ? 1 : -1;
    Vector3 l = Vector3Subtract(from, ORIGIN);
    auto Next = [](float p, float d, int s) { if (fabsf(d) < 1e-6f) return 1e9f; float b = s > 0 ? floorf(p) + 1 - p : p - floorf(p); return b / fabsf(d); };
    float tx = Next(l.x, dir.x, sx), ty = Next(l.y, dir.y, sy), tz = Next(l.z, dir.z, sz);
    float dx = fabsf(dir.x) > 1e-6f ? 1 / fabsf(dir.x) : 1e9f, dy = fabsf(dir.y) > 1e-6f ? 1 / fabsf(dir.y) : 1e9f, dz = fabsf(dir.z) > 1e-6f ? 1 / fabsf(dir.z) : 1e9f;
    float t = 0;
    while (t <= reach) {
        if (Solid(x, y, z)) { hit[0] = x; hit[1] = y; hit[2] = z; before[0] = px; before[1] = py; before[2] = pz; return true; }
        px = x; py = y; pz = z;
        if (tx < ty && tx < tz) { x += sx; t = tx; tx += dx; }
        else if (ty < tz) { y += sy; t = ty; ty += dy; }
        else { z += sz; t = tz; tz += dz; }
    }
    return false;
}

// Does a box (centre, half size) overlap any block?
static bool BoxHits(Vector3 c, Vector3 h) {
    int x0, y0, z0, x1, y1, z1;
    Cell(Vector3Subtract(c, h), x0, y0, z0);
    Cell(Vector3Add(c, h), x1, y1, z1);
    for (int x = x0; x <= x1; x++)
        for (int y = y0; y <= y1; y++)
            for (int z = z0; z <= z1; z++)
                if (Solid(x, y, z)) return true;
    return false;
}

static std::string savePath;
static void Save() {
    if (!changed || shared || savePath.empty()) return;
    if (FILE* f = fopen(savePath.c_str(), "wb")) {
        fwrite("VOX1", 1, 4, f);
        fwrite(grid, 1, sizeof grid, f);
        fclose(f);
        changed = false;
    }
}
static void Load() {
    FILE* f = savePath.empty() ? nullptr : fopen(savePath.c_str(), "rb");
    char magic[4] = {};
    if (f && fread(magic, 1, 4, f) == 4 && !memcmp(magic, "VOX1", 4) && fread(grid, 1, sizeof grid, f) == sizeof grid) {
        for (auto& row : chunks) for (auto& c : row) c.dirty = true;
    } else Generate();
    if (f) fclose(f);
    changed = false;
}

}   // namespace vox
