// Do raw empty-sensor frames (or raw finger frames) match an enrolled print?
// Usage: empty_eval <template dir> <dataset dir>
#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>
extern "C" {
#include "gx5503-image.h"
}
#include "gx5503-match.h"
namespace fs = std::filesystem;
using Bytes = std::vector<unsigned char>;
static Bytes slurp(const fs::path& p) { std::ifstream f(p, std::ios::binary); return Bytes((std::istreambuf_iterator<char>(f)), {}); }
int main(int, char** argv)
{
    std::vector<fs::path> files;
    for (auto& e : fs::directory_iterator(argv[1])) if (e.path().extension() == ".u8") files.push_back(e.path());
    std::vector<Gx5503Features*> T;
    for (auto& p : files) { Bytes b = slurp(p); T.push_back(gx5503_match_extract(b.data())); }
    for (const char* lab : {"enroll", "genuine", "impostor"}) {
        int n_bg = 0, acc_bg = 0, n_fr = 0, acc_fr = 0; double max_bg = 0; int max_inl = 0, kp_min = 1 << 30, kp_max = 0;
        for (auto& e : fs::directory_iterator(fs::path(argv[2]) / lab)) {
            std::string n = e.path().filename().string();
            bool is_bg = n.find("-bg") != std::string::npos, first = n.find("-frame-1") != std::string::npos;
            if (!is_bg && !first) continue;
            static guint16 fr[GX5503_IMG_PIXELS]; guint8 img[GX5503_IMG_PIXELS];
            Bytes r = slurp(e.path()); if (!gx5503_image_decode(r.data(), r.size(), fr)) continue;
            gx5503_image_process(fr, NULL, img);
            Gx5503Features* f = gx5503_match_extract(img);
            bool acc = false; double best = 0; int inl = 0;
            if (gx5503_match_keypoints(f) >= GX5503_MATCH_MIN_KEYPOINTS)
                for (auto* t : T) { Gx5503MatchResult res; if (!gx5503_match_compare(f, t, &res)) continue; acc |= gx5503_match_accept(&res) != 0; if (res.overlap >= 0.25) { best = std::max(best, res.correlation); inl = std::max(inl, res.inliers); } }
            if (is_bg) { n_bg++; acc_bg += acc; max_bg = std::max(max_bg, best); max_inl = std::max(max_inl, inl); kp_min = std::min(kp_min, gx5503_match_keypoints(f)); kp_max = std::max(kp_max, gx5503_match_keypoints(f)); }
            else { n_fr++; acc_fr += acc; }
            gx5503_match_free(f);
        }
        printf("%-9s raw empty frames accepted: %d/%d (best correlation %.2f, most keypoints agreeing %d, keypoints found %d..%d) | raw first finger frames accepted: %d/%d\n", lab, acc_bg, n_bg, max_bg, max_inl, kp_min, kp_max, acc_fr, n_fr);
    }
    return 0;
}
