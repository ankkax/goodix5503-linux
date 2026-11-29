// Runs the driver's real matcher (gx5503-match.cpp) and image code over the
// recorded dataset. Usage: match_eval <dataset dir> [--tail]
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <vector>
extern "C" {
#include "gx5503-image.h"
}
#include "gx5503-match.h"

namespace fs = std::filesystem;
using Bytes = std::vector<unsigned char>;

static Bytes slurp(const fs::path& p)
{
    std::ifstream f(p, std::ios::binary);
    return Bytes((std::istreambuf_iterator<char>(f)), {});
}

struct Frame { Gx5503Features* f; int kp; };
using Touch = std::vector<Frame>;

static Bytes g_stale_bg;   // if set, used instead of each touch's own background
static bool g_no_bg = false; // process probes without any background

static std::vector<Touch> load(const fs::path& dir)
{
    std::map<std::string, std::vector<fs::path>> by_touch;
    std::map<std::string, fs::path> bgs;
    for (auto& e : fs::directory_iterator(dir)) {
        std::string n = e.path().filename().string();
        if (n.rfind("touch-", 0) != 0) continue;
        std::string key = n.substr(0, 8);
        if (n.find("-bg") != std::string::npos) bgs[key] = e.path();
        else by_touch[key].push_back(e.path());
    }
    std::vector<Touch> out;
    for (auto& [key, files] : by_touch) {
        std::sort(files.begin(), files.end());
        Bytes bgraw = (!g_stale_bg.empty() && dir.filename() != "enroll") ? g_stale_bg : slurp(bgs[key]);
        static guint16 bg[GX5503_IMG_PIXELS], fr[GX5503_IMG_PIXELS];
        guint8 img[GX5503_IMG_PIXELS];
        if (!gx5503_image_decode(bgraw.data(), bgraw.size(), bg)) continue;
        Touch t;
        for (auto& p : files) {
            Bytes raw = slurp(p);
            if (!gx5503_image_decode(raw.data(), raw.size(), fr)) continue;
            gx5503_image_process(fr, (g_no_bg && dir.filename() != "enroll") ? NULL : bg, img);
            Gx5503Features* f = gx5503_match_extract(img);
            t.push_back({f, gx5503_match_keypoints(f)});
        }
        out.push_back(t);
    }
    return out;
}

struct Best { double corr = 0; int inl = 0; double ov = 0; bool accept = false; };

static Best best_of(const Frame& probe, const std::vector<Frame>& templates)
{
    Best b;
    for (auto& t : templates) {
        Gx5503MatchResult r;
        if (!gx5503_match_compare(probe.f, t.f, &r)) continue;
        bool acc = gx5503_match_accept(&r);
        if (acc) b.accept = true;
        if (r.inliers >= 3 && r.overlap >= 0.25 && r.correlation > b.corr) { b.corr = r.correlation; b.inl = r.inliers; b.ov = r.overlap; }
    }
    return b;
}

int main(int argc, char** argv)
{
    fs::path ds = argv[1];
    bool tail = argc > 2 && !strcmp(argv[2], "--tail");
    if (argc > 3 && !strcmp(argv[2], "--stale-bg")) g_stale_bg = slurp(argv[3]);
    if (argc > 2 && !strcmp(argv[2], "--no-bg")) g_no_bg = true;
    auto E = load(ds / "enroll"), G = load(ds / "genuine"), I = load(ds / "impostor");
    std::vector<Frame> T;
    for (auto& t : E) T.push_back(t[0]);

    std::vector<int> kps;
    for (auto* s : {&E, &G, &I}) for (auto& t : *s) for (auto& f : t) kps.push_back(f.kp);
    std::sort(kps.begin(), kps.end());
    printf("frames %zu, keypoints min %d, 5th pct %d, median %d, max %d\n", kps.size(), kps.front(), kps[kps.size() / 20], kps[kps.size() / 2], kps.back());

    int g1 = 0, g3 = 0, g5 = 0; std::vector<double> gc;
    for (auto& t : G) {
        Best b = best_of(t[0], T); gc.push_back(b.corr);
        g1 += b.accept;
        bool a3 = false, a5 = false;
        for (size_t k = 0; k < t.size(); k++) { bool a = best_of(t[k], T).accept; if (k < 3) a3 |= a; a5 |= a; }
        g3 += a3; g5 += a5;
    }
    std::sort(gc.begin(), gc.end());
    printf("genuine touches accepted: first frame %d/%zu, any of 3 frames %d/%zu, any of 5 %d/%zu\n", g1, G.size(), g3, G.size(), g5, G.size());
    printf("genuine best correlation (first frame):"); for (double c : gc) printf(" %.2f", c); printf("\n");

    int ia_frames = 0, ia_touches = 0, nframes = 0; std::vector<double> ic;
    for (auto& t : I) { bool any = false; for (auto& f : t) { Best b = best_of(f, T); ic.push_back(b.corr); ia_frames += b.accept; any |= b.accept; nframes++; } ia_touches += any; }
    std::sort(ic.begin(), ic.end());
    printf("impostor accepted: %d/%d frames, %d/%zu touches\n", ia_frames, nframes, ia_touches, I.size());
    printf("impostor best correlation: median %.2f, 99th pct %.2f, top:", ic[ic.size() / 2], ic[ic.size() * 99 / 100]);
    for (size_t k = ic.size() - 6; k < ic.size(); k++) printf(" %.2f", ic[k]); printf("\n");

    if (tail) {
        std::vector<Frame> right = T, other;
        for (auto& t : G) for (auto& f : t) right.push_back(f);
        for (auto& t : I) for (auto& f : t) other.push_back(f);
        long n = 0, acc = 0; std::vector<double> top;
        for (auto& a : right) for (auto& b : other) {
            for (int dir = 0; dir < 2; dir++) {
                Gx5503MatchResult r; n++;
                if (!gx5503_match_compare(dir ? a.f : b.f, dir ? b.f : a.f, &r)) continue;
                acc += gx5503_match_accept(&r);
                if (r.inliers >= 3 && r.overlap >= 0.25) top.push_back(r.correlation);
            }
        }
        std::sort(top.begin(), top.end());
        printf("cross-finger pairs: %ld, accepted %ld; aligned %zu; correlation top:", n, acc, top.size());
        for (size_t k = top.size() - 8; k < top.size(); k++) printf(" %.2f", top[k]); printf("\n");
        for (double thr : {0.70, 0.75, 0.78, 0.80, 0.82}) printf("  pairs above %.2f: %ld\n", thr, (long) (top.end() - std::lower_bound(top.begin(), top.end(), thr)));
    }
    return 0;
}
