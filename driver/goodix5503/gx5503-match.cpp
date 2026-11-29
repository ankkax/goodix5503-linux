/*
 * Goodix 27c6:5503 driver for libfprint - fingerprint matching
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA
 */

#include "gx5503-match.h"

#include <opencv2/core.hpp>
#include <opencv2/features2d.hpp>
#include <opencv2/imgproc.hpp>

#include <cmath>
#include <cstring>
#include <vector>

namespace {

/* Features are extracted from an enlarged, contrast equalized image: SIFT
 * finds too little in 64 x 80 pixels. Distances below are in enlarged pixels. */
constexpr int upscale = 3;
constexpr double clahe_clip = 3.0;
constexpr int clahe_tiles = 4;

/* Ridge image: band-pass that keeps the ridges and drops both pixel noise and
 * slow changes in contact pressure. */
constexpr double ridge_sigma_fine = 1.5;
constexpr double ridge_sigma_coarse = 12.0;

/* Keep only the strongest keypoints. A finger gives 40 to 80; the cap bounds
 * the work for a frame of noise, which can produce thousands. */
constexpr int max_keypoints = 200;

/* Lowe's ratio test for descriptor matches. */
constexpr float ratio_test = 0.85f;

/* Alignment search. */
constexpr double min_pair_distance = 6.0;  /* two points this close fix no angle */
constexpr double max_length_change = 0.12; /* a finger does not change size */
constexpr double inlier_distance = 6.0;
constexpr int min_inliers = 3;

/* Decision. Two kinds of evidence, either of which is enough:
 *
 *  - the ridges correlate strongly once aligned. Between different fingers
 *    the correlation stayed below 0.76 in 47000 recorded comparisons.
 *  - many keypoints agree on the alignment. Different fingers never got more
 *    than 6 to agree, and each additional one was about seven times rarer.
 *    This covers touches where the skin is stretched differently than when
 *    enrolling: the rigid alignment is right, but the ridges drift out of
 *    step away from the keypoints and the correlation suffers. A moderate
 *    correlation is still required, so that something other than ridges
 *    lining up (sensor fixed pattern left in both images) is not enough.
 */
constexpr double min_overlap = 0.25;
constexpr int min_overlap_pixels = 50;
constexpr double min_correlation = 0.82;
constexpr int strong_inliers = 10;
constexpr double strong_inliers_min_correlation = 0.50;

struct Rigid {
    double c = 1, s = 0, tx = 0, ty = 0;

    cv::Point2d apply(const cv::Point2f& p) const
    {
        return {c * p.x - s * p.y + tx, s * p.x + c * p.y + ty};
    }
};

/* Rotation + shift taking the segment a1-a2 onto b1-b2 (midpoints coincide). */
bool rigid_from_pair(const cv::Point2f& a1, const cv::Point2f& a2,
                     const cv::Point2f& b1, const cv::Point2f& b2, Rigid& out)
{
    const cv::Point2d va = cv::Point2d(a2) - cv::Point2d(a1);
    const cv::Point2d vb = cv::Point2d(b2) - cv::Point2d(b1);
    const double la = std::hypot(va.x, va.y);
    const double lb = std::hypot(vb.x, vb.y);

    if (la < min_pair_distance || lb < min_pair_distance)
        return false;
    if (std::abs(la - lb) > max_length_change * std::max(la, lb))
        return false;

    const double angle = std::atan2(vb.y, vb.x) - std::atan2(va.y, va.x);
    out.c = std::cos(angle);
    out.s = std::sin(angle);
    const cv::Point2d ma = (cv::Point2d(a1) + cv::Point2d(a2)) * 0.5;
    const cv::Point2d mb = (cv::Point2d(b1) + cv::Point2d(b2)) * 0.5;
    out.tx = mb.x - (out.c * ma.x - out.s * ma.y);
    out.ty = mb.y - (out.s * ma.x + out.c * ma.y);
    return true;
}

/* Least squares rotation + shift for the given correspondences. */
bool rigid_fit(const std::vector<cv::Point2f>& a,
               const std::vector<cv::Point2f>& b,
               const std::vector<int>& idx, Rigid& out)
{
    if (idx.size() < 2)
        return false;

    cv::Point2d ca(0, 0), cb(0, 0);
    for (int i : idx) {
        ca += cv::Point2d(a[i]);
        cb += cv::Point2d(b[i]);
    }
    ca *= 1.0 / idx.size();
    cb *= 1.0 / idx.size();

    double sxx = 0, sxy = 0;
    for (int i : idx) {
        const cv::Point2d pa = cv::Point2d(a[i]) - ca;
        const cv::Point2d pb = cv::Point2d(b[i]) - cb;
        sxx += pa.x * pb.x + pa.y * pb.y;
        sxy += pa.x * pb.y - pa.y * pb.x;
    }
    if (sxx == 0 && sxy == 0)
        return false;

    const double angle = std::atan2(sxy, sxx);
    out.c = std::cos(angle);
    out.s = std::sin(angle);
    out.tx = cb.x - (out.c * ca.x - out.s * ca.y);
    out.ty = cb.y - (out.s * ca.x + out.c * ca.y);
    return true;
}

std::vector<int> find_inliers(const std::vector<cv::Point2f>& a,
                              const std::vector<cv::Point2f>& b,
                              const Rigid& t, double* residual)
{
    std::vector<int> in;
    double sum = 0;

    for (std::size_t i = 0; i < a.size(); i++) {
        const cv::Point2d d = t.apply(a[i]) - cv::Point2d(b[i]);
        const double dist = std::hypot(d.x, d.y);
        if (dist < inlier_distance) {
            in.push_back(static_cast<int>(i));
            sum += dist;
        }
    }
    if (residual)
        *residual = sum;
    return in;
}

/* Inliers that sit on different spots: SIFT often reports several keypoints
 * (orientations, scales) for one location, which is one piece of evidence. */
int distinct_positions(const std::vector<cv::Point2f>& pts,
                       const std::vector<int>& idx)
{
    std::vector<cv::Point> seen;

    for (int i : idx) {
        const cv::Point p(cvRound(pts[i].x / upscale), cvRound(pts[i].y / upscale));
        bool found = false;
        for (const auto& q : seen)
            if (q == p) {
                found = true;
                break;
            }
        if (!found)
            seen.push_back(p);
    }
    return static_cast<int>(seen.size());
}

} // namespace

struct Gx5503Features {
    std::vector<cv::Point2f> points; /* keypoint positions, enlarged pixels */
    cv::Mat descriptors;             /* one SIFT descriptor per point */
    cv::Mat ridges;                  /* CV_32F band-passed image, enlarged */
};

Gx5503Features* gx5503_match_extract(const unsigned char* image)
{
    /* No C++ exception may unwind into the C caller. */
    try {
        const cv::Mat src(GX5503_MATCH_IMG_HEIGHT, GX5503_MATCH_IMG_WIDTH,
                          CV_8UC1, const_cast<unsigned char*>(image));
        cv::Mat equalized, big, big_f, fine, coarse;

        cv::createCLAHE(clahe_clip, cv::Size(clahe_tiles, clahe_tiles))
            ->apply(src, equalized);
        cv::resize(equalized, big, cv::Size(), upscale, upscale, cv::INTER_CUBIC);

        auto features = new Gx5503Features;
        try {
            std::vector<cv::KeyPoint> keypoints;
            cv::SIFT::create(max_keypoints)->detectAndCompute(big, cv::noArray(), keypoints,
                                                 features->descriptors);
            features->points.reserve(keypoints.size());
            for (const auto& k : keypoints)
                features->points.push_back(k.pt);

            big.convertTo(big_f, CV_32F);
            cv::GaussianBlur(big_f, fine, cv::Size(), ridge_sigma_fine);
            cv::GaussianBlur(big_f, coarse, cv::Size(), ridge_sigma_coarse);
            features->ridges = fine - coarse;
        }
        catch (...) {
            delete features;
            throw;
        }
        return features;
    }
    catch (...) {
        return nullptr;
    }
}

void gx5503_match_free(Gx5503Features* features) { delete features; }

int gx5503_match_keypoints(const Gx5503Features* features)
{
    return features ? static_cast<int>(features->points.size()) : 0;
}

/* Compares @probe with @enrolled. Returns 1 and fills @result if an alignment
 * was found (whether or not it is good enough), 0 if there is none. */
int gx5503_match_compare(const Gx5503Features* probe,
                         const Gx5503Features* enrolled,
                         Gx5503MatchResult* result)
{
    result->correlation = 0;
    result->overlap = 0;
    result->inliers = 0;

    try {
        if (!probe || !enrolled || probe->points.size() < 2 ||
            enrolled->points.size() < 2)
            return 0;

        /* Stage 1a: descriptor matches, each enrolled keypoint used once. */
        std::vector<std::vector<cv::DMatch>> knn;
        cv::BFMatcher::create()->knnMatch(probe->descriptors,
                                          enrolled->descriptors, knn, 2);

        std::vector<cv::Point2f> a, b;
        std::vector<char> used(enrolled->points.size(), 0);
        for (const auto& m : knn) {
            if (m.size() < 2 || !(m[0].distance < ratio_test * m[1].distance))
                continue;
            if (m[0].queryIdx < 0 || m[0].trainIdx < 0 ||
                static_cast<std::size_t>(m[0].queryIdx) >= probe->points.size() ||
                static_cast<std::size_t>(m[0].trainIdx) >= enrolled->points.size())
                continue;
            if (used[m[0].trainIdx])
                continue;
            used[m[0].trainIdx] = 1;
            a.push_back(probe->points[m[0].queryIdx]);
            b.push_back(enrolled->points[m[0].trainIdx]);
        }
        if (a.size() < static_cast<std::size_t>(min_inliers))
            return 0;

        /* Stage 1b: the rotation + shift most matches agree on. Every pair of
         * matches proposes one; with a few dozen matches trying them all is
         * cheap, and unlike random sampling it always gives the same answer. */
        Rigid best;
        std::vector<int> best_inliers;
        double best_residual = 0;
        for (std::size_t i = 0; i < a.size(); i++) {
            for (std::size_t j = i + 1; j < a.size(); j++) {
                Rigid t;
                double residual;
                if (!rigid_from_pair(a[i], a[j], b[i], b[j], t))
                    continue;
                auto in = find_inliers(a, b, t, &residual);
                if (in.size() > best_inliers.size() ||
                    (in.size() == best_inliers.size() && !in.empty() &&
                     residual < best_residual)) {
                    best = t;
                    best_inliers = std::move(in);
                    best_residual = residual;
                }
            }
        }
        if (best_inliers.size() < static_cast<std::size_t>(min_inliers))
            return 0;

        /* Refine on the agreeing matches, then see who still agrees. */
        Rigid refined;
        if (rigid_fit(a, b, best_inliers, refined)) {
            auto in = find_inliers(a, b, refined, nullptr);
            if (in.size() >= best_inliers.size()) {
                best = refined;
                best_inliers = std::move(in);
            }
        }
        result->inliers = distinct_positions(a, best_inliers);

        /* Stage 2: ridge correlation over the shared area. */
        cv::Mat warp(2, 3, CV_64F);
        warp.at<double>(0, 0) = best.c;
        warp.at<double>(0, 1) = -best.s;
        warp.at<double>(0, 2) = best.tx;
        warp.at<double>(1, 0) = best.s;
        warp.at<double>(1, 1) = best.c;
        warp.at<double>(1, 2) = best.ty;
        const cv::Size size = enrolled->ridges.size();
        cv::Mat moved, mask;
        cv::warpAffine(probe->ridges, moved, warp, size, cv::INTER_LINEAR,
                       cv::BORDER_CONSTANT, cv::Scalar(0));
        cv::warpAffine(cv::Mat(probe->ridges.size(), CV_8UC1, cv::Scalar(255)),
                       mask, warp, size, cv::INTER_NEAREST, cv::BORDER_CONSTANT,
                       cv::Scalar(0));
        /* Stay clear of the border, where the band-pass is unreliable. */
        cv::erode(mask, mask, cv::Mat(), cv::Point(-1, -1), upscale);

        const int shared = cv::countNonZero(mask);
        result->overlap = static_cast<double>(shared) / (size.width * size.height);
        if (shared < min_overlap_pixels)
            return 1;

        const cv::Scalar mean_a = cv::mean(moved, mask);
        const cv::Scalar mean_b = cv::mean(enrolled->ridges, mask);
        double saa = 0, sbb = 0, sab = 0;
        for (int y = 0; y < size.height; y++) {
            const float* pa = moved.ptr<float>(y);
            const float* pb = enrolled->ridges.ptr<float>(y);
            const unsigned char* pm = mask.ptr<unsigned char>(y);
            for (int x = 0; x < size.width; x++) {
                if (!pm[x])
                    continue;
                const double da = pa[x] - mean_a[0];
                const double db = pb[x] - mean_b[0];
                saa += da * da;
                sbb += db * db;
                sab += da * db;
            }
        }
        const double denom = std::sqrt(saa * sbb);
        result->correlation = denom > 0 ? sab / denom : 0;
        return 1;
    }
    catch (...) {
        result->correlation = 0;
        result->overlap = 0;
        result->inliers = 0;
        return 0;
    }
}

/* Whether a comparison shows the same finger. */
int gx5503_match_accept(const Gx5503MatchResult* result)
{
    if (result->overlap < min_overlap)
        return 0;

    return (result->inliers >= min_inliers &&
            result->correlation >= min_correlation) ||
           (result->inliers >= strong_inliers &&
            result->correlation >= strong_inliers_min_correlation);
}
