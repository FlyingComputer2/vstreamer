#include "components/h264_frame_rc.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>

namespace vstreamer
{
namespace
{

/* An encoder whose frame sizes halve every 6 QP: idr_q0 / p_q0 are the sizes in bits at QP 0. */
struct model
{
    double idr_q0;
    double p_q0;
    double bits(bool idr, int qp) const { return (idr ? idr_q0 : p_q0) * std::exp2(-qp / 6.0); }
};

struct result
{
    double bitrate = 0;
    double max_idr_frames = 0; /* largest IDR, in mean frames */
    int    max_drop = 0;       /* largest QP decrease between two frames */
    int    qp = 0;
};

result run(h264_frame_rc &rc, const h264_frame_rc::settings &s, const model &m, int frames,
           int skip)
{
    result       r;
    const double budget = static_cast<double>(s.bitrate) / s.fps;
    double       total = 0;
    int          last = -1;
    for (int i = 0; i < frames; ++i)
    {
        const bool   idr = i % s.gop == 0;
        const int    qp = rc.frame_qp(idr, s);
        const double b = m.bits(idr, qp);
        rc.update(b, idr, qp, s);
        EXPECT_GE(qp, s.qp_min);
        EXPECT_LE(qp, s.qp_max);
        if (i >= skip)
        {
            total += b;
            if (idr)
            {
                r.max_idr_frames = std::max(r.max_idr_frames, b / budget);
            }
            r.max_drop = std::max(r.max_drop, last - qp);
        }
        last = qp;
    }
    r.bitrate = total / (frames - skip) * s.fps;
    r.qp = rc.qp();
    return r;
}

h264_frame_rc::settings settings_of(int gop, int idr_max)
{
    h264_frame_rc::settings s;
    s.bitrate = 3000000;
    s.fps = 30;
    s.gop = gop;
    s.idr_max = idr_max;
    return s;
}

/* At one QP an IDR is 15 times a P frame here. */
constexpr model k_scene {48e6, 3.2e6};

TEST(H264FrameRcTest, WithoutLimitLongGopHasLargeIdr)
{
    h264_frame_rc rc;
    const auto    s = settings_of(30, 0);
    rc.reset(s.qp_min, s.qp_max);
    const result r = run(rc, s, k_scene, 1200, 600);
    EXPECT_NEAR(r.bitrate, s.bitrate, 0.1 * s.bitrate);
    EXPECT_GT(r.max_idr_frames, 8.0);
}

TEST(H264FrameRcTest, LimitHoldsAtEveryGop)
{
    for (const int gop : {10, 15, 30, 60, 120})
    {
        h264_frame_rc rc;
        const auto    s = settings_of(gop, 3);
        rc.reset(s.qp_min, s.qp_max);
        const result r = run(rc, s, k_scene, 2400, 1200);
        EXPECT_LE(r.max_idr_frames, 3.0 + 1e-9) << "gop " << gop;
        /* A short GOP is over before the P frames are back at the common QP: it can stay below
         * the bitrate, never above. */
        EXPECT_LE(r.bitrate, 1.1 * s.bitrate) << "gop " << gop;
        if (gop >= 30)
        {
            EXPECT_GE(r.bitrate, 0.9 * s.bitrate) << "gop " << gop;
        }
    }
}

TEST(H264FrameRcTest, QualityReturnsOneStepPerFrameAfterALimitedIdr)
{
    h264_frame_rc rc;
    const auto    s = settings_of(30, 3);
    rc.reset(s.qp_min, s.qp_max);
    const result r = run(rc, s, k_scene, 1200, 600);
    EXPECT_EQ(r.max_drop, 1);
}

TEST(H264FrameRcTest, LimitDoesNothingWhenIdrsAreSmall)
{
    /* GOP 2: an IDR cannot exceed two mean frames. */
    h264_frame_rc a;
    h264_frame_rc b;
    const auto    off = settings_of(2, 0);
    const auto    on = settings_of(2, 3);
    a.reset(off.qp_min, off.qp_max);
    b.reset(on.qp_min, on.qp_max);
    run(a, off, k_scene, 300, 0); /* past the start-up at the middle QP */
    run(b, off, k_scene, 300, 0);
    for (int i = 0; i < 300; ++i)
    {
        const bool idr = i % 2 == 0;
        const int  qa = a.frame_qp(idr, off);
        const int  qb = b.frame_qp(idr, on);
        ASSERT_EQ(qa, qb) << "frame " << i;
        a.update(k_scene.bits(idr, qa), idr, qa, off);
        b.update(k_scene.bits(idr, qb), idr, qb, on);
    }
}

TEST(H264FrameRcTest, FollowsALargerSceneFromTheNextIdr)
{
    h264_frame_rc rc;
    const auto    s = settings_of(30, 3);
    rc.reset(s.qp_min, s.qp_max);
    run(rc, s, k_scene, 600, 0);
    const model busy {2 * k_scene.idr_q0, k_scene.p_q0};
    /* The first IDR of the new scene is a surprise; every later one is within the limit. */
    const result r = run(rc, s, busy, 600, 1);
    EXPECT_LE(r.max_idr_frames, 3.0 + 1e-9);
}

TEST(H264FrameRcTest, QpMaxWinsOverTheLimit)
{
    h264_frame_rc rc;
    auto          s = settings_of(30, 1);
    s.qp_max = 30;
    rc.reset(s.qp_min, s.qp_max);
    const result r = run(rc, s, k_scene, 600, 300);
    EXPECT_GT(r.max_idr_frames, 1.0);
}

}  // namespace
}  // namespace vstreamer
