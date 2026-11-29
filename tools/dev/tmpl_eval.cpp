// Coverage of an enrolled print: how similar its images are to each other, and how
// many recorded genuine / wrong-finger frames it accepts.
// Usage: tmpl_eval <template dir> <dataset dir>
#include <algorithm>
#include <cstdio>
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
static std::vector<std::vector<Gx5503Features*>> load(const fs::path& dir)
{
    std::map<std::string, std::vector<fs::path>> by; std::map<std::string, fs::path> bgs;
    for (auto& e : fs::directory_iterator(dir)) { std::string n = e.path().filename().string(); if (n.rfind("touch-", 0)) continue; std::string k = n.substr(0, 8); if (n.find("-bg") != std::string::npos) bgs[k] = e.path(); else by[k].push_back(e.path()); }
    std::vector<std::vector<Gx5503Features*>> out;
    for (auto& [k, files] : by) {
        std::sort(files.begin(), files.end());
        static guint16 bg[GX5503_IMG_PIXELS], fr[GX5503_IMG_PIXELS]; guint8 img[GX5503_IMG_PIXELS];
        Bytes b = slurp(bgs[k]); gx5503_image_decode(b.data(), b.size(), bg);
        std::vector<Gx5503Features*> t;
        for (auto& p : files) { Bytes r = slurp(p); gx5503_image_decode(r.data(), r.size(), fr); if (gx5503_image_contrast(fr, bg) < 150) continue; gx5503_image_process(fr, bg, img); t.push_back(gx5503_match_extract(img)); }
        if (!t.empty()) out.push_back(t);
    }
    return out;
}
int main(int, char** argv)
{
    std::vector<fs::path> files;
    for (auto& e : fs::directory_iterator(argv[1])) if (e.path().extension() == ".u8") files.push_back(e.path());
    std::sort(files.begin(), files.end());
    std::vector<Gx5503Features*> T;
    for (auto& p : files) { Bytes b = slurp(p); T.push_back(gx5503_match_extract(b.data())); }

    // similarity of each enrolled image to the ones enrolled before it
    printf("largest overlap of each image with an earlier matching image (in enrolment order):\n ");
    int dup80 = 0, dup70 = 0;
    for (size_t i = 0; i < T.size(); i++) {
        double best = 0;
        for (size_t j = 0; j < i; j++) { Gx5503MatchResult r; if (gx5503_match_compare(T[i], T[j], &r) && gx5503_match_accept(&r)) best = std::max(best, r.overlap); }
        printf(" %2.0f%%", best * 100); dup80 += best >= 0.80; dup70 += best >= 0.70;
    }
    printf("\n  images that repeat an earlier one with >=80%% overlap: %d of %zu   (>=70%%: %d)\n", dup80, T.size(), dup70);

    auto G = load(fs::path(argv[2]) / "genuine"), I = load(fs::path(argv[2]) / "impostor");
    auto accepts = [&](Gx5503Features* f) { for (auto* t : T) { Gx5503MatchResult r; if (gx5503_match_compare(f, t, &r) && gx5503_match_accept(&r)) return true; } return false; };
    int g1 = 0, gany = 0; for (auto& t : G) { g1 += accepts(t[0]); bool a = false; for (auto* f : t) a |= accepts(f); gany += a; }
    int i_f = 0, i_n = 0; for (auto& t : I) for (auto* f : t) { i_f += accepts(f); i_n++; }
    printf("recorded genuine touches accepted: first frame %d/%zu, any frame %d/%zu\n", g1, G.size(), gany, G.size());
    printf("recorded wrong-finger frames accepted: %d/%d\n", i_f, i_n);
    return 0;
}
