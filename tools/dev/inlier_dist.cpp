// Joint distribution of (agreeing keypoints, correlation) for cross-finger and same-finger pairs.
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
static Bytes slurp(const fs::path& p) { std::ifstream f(p, std::ios::binary); return Bytes((std::istreambuf_iterator<char>(f)), {}); }
static std::vector<Gx5503Features*> load(const fs::path& dir, bool first_only)
{
    std::map<std::string, std::vector<fs::path>> by; std::map<std::string, fs::path> bgs;
    for (auto& e : fs::directory_iterator(dir)) { std::string n = e.path().filename().string(); if (n.rfind("touch-", 0)) continue; std::string k = n.substr(0, 8); if (n.find("-bg") != std::string::npos) bgs[k] = e.path(); else by[k].push_back(e.path()); }
    std::vector<Gx5503Features*> out;
    for (auto& [k, files] : by) {
        std::sort(files.begin(), files.end());
        static guint16 bg[GX5503_IMG_PIXELS], fr[GX5503_IMG_PIXELS]; guint8 img[GX5503_IMG_PIXELS];
        Bytes b = slurp(bgs[k]); gx5503_image_decode(b.data(), b.size(), bg);
        for (auto& p : files) { Bytes r = slurp(p); gx5503_image_decode(r.data(), r.size(), fr);
            if (gx5503_image_contrast(fr, bg) < 150) continue;
            gx5503_image_process(fr, bg, img); out.push_back(gx5503_match_extract(img)); if (first_only) break; }
    }
    return out;
}
int main(int, char** argv)
{
    fs::path ds = argv[1];
    auto E = load(ds / "enroll", false), G = load(ds / "genuine", false), I = load(ds / "impostor", false);
    std::vector<Gx5503Features*> right = E; right.insert(right.end(), G.begin(), G.end());
    std::map<int, long> hist_imp, hist_gen; std::map<int, double> maxcorr_imp;
    long n_imp = 0, n_gen = 0;
    for (auto* a : right) for (auto* b : I) for (int d = 0; d < 2; d++) {
        Gx5503MatchResult r; n_imp++;
        if (!gx5503_match_compare(d ? a : b, d ? b : a, &r) || r.overlap < 0.25) continue;
        hist_imp[r.inliers]++; maxcorr_imp[r.inliers] = std::max(maxcorr_imp[r.inliers], r.correlation);
    }
    // same finger: every genuine frame against every enrolment frame
    std::map<int, std::vector<double>> gen;
    for (auto* a : G) for (auto* b : E) { Gx5503MatchResult r; n_gen++; if (!gx5503_match_compare(a, b, &r) || r.overlap < 0.25) continue; hist_gen[r.inliers]++; gen[r.inliers].push_back(r.correlation); }
    printf("cross-finger pairs: %ld   same-finger pairs: %ld\n", n_imp, n_gen);
    printf("agreeing keypoints | cross-finger pairs (max correlation) | same-finger pairs (share with correlation < 0.82)\n");
    for (int k = 3; k <= 40; k++) {
        long gi = hist_gen.count(k) ? hist_gen[k] : 0, ii = hist_imp.count(k) ? hist_imp[k] : 0;
        if (!gi && !ii) continue;
        long low = 0; if (gi) for (double c : gen[k]) low += c < 0.82;
        printf("  %2d               | %6ld  (%.2f)                    | %5ld  (%ld below 0.82)\n", k, ii, ii ? maxcorr_imp[k] : 0.0, gi, low);
    }
    return 0;
}
