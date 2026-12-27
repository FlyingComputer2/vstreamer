#ifndef VSTREAMER_COMPONENTS_H264_FRAME_RC_HPP
#define VSTREAMER_COMPONENTS_H264_FRAME_RC_HPP

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace vstreamer
{

/*
 * Frame-level rate control for an encoder that takes one QP per frame (h264_encoder_esp32p4).
 *
 * The virtual buffer holds coded bits minus the budget; the next frame aims at the budget less
 * 1/(fps * repay) of the buffer. IDR and P sizes are filtered apart, and the prediction is the
 * mean frame of a GOP, (idr + (gop - 1) * p) / gop, so IDR bits count at every GOP length: at
 * GOP 1 it is the IDR size alone, at long GOPs nearly the P size. An IDR comes once per GOP,
 * maybe many QP steps ago, so its size is kept scaled to QP 0 (6 QP per halving) and predicted at
 * the QP it would get now. The QP moves a fraction of the step the predicted size needs, at most
 * k_max_step per frame, once both sizes the GOP needs are known.
 *
 * IDR limit: at one QP for all frames an IDR of a long GOP is ten or more mean frames, a burst
 * that a slow link takes longer to send than the sender's queue lets packets wait. idr_max caps
 * it, in mean frames (bitrate / fps), by a higher QP for the IDR alone. The P frames after it
 * come back to the common QP one step at a time: at once, the first of them would spend the bits
 * the IDR saved. In a short GOP (about 5 to 15) of a scene with costly IDRs that return takes most
 * of the GOP, and the stream stays below the bitrate. The limit works on the size of the last IDRs, so the first one after reset()
 * and one after a scene change can exceed it.
 *
 * Not thread-safe.
 */
class h264_frame_rc
{
public:
    struct settings
    {
        uint32_t bitrate = 4000000; /* bit/s */
        int      fps = 30;
        int      gop = 30;
        int      qp_min = 20;
        int      qp_max = 51;
        int      idr_max = 0; /* mean frames; 0 = no limit */
    };

    void reset(int qp_min, int qp_max)
    {
        *this = h264_frame_rc {};
        qp_ = std::clamp((qp_min + qp_max) / 2, qp_min, qp_max);
        last_qp_ = qp_;
    }

    /* The common QP: what every frame gets outside an IDR limit. */
    [[nodiscard]] int qp() const { return qp_; }

    /* QP to encode the next frame with. */
    [[nodiscard]] int frame_qp(bool idr, const settings &s) const
    {
        const int q = idr ? idr_qp(s) : std::max(qp_, last_qp_ - k_max_step);
        return std::clamp(q, s.qp_min, s.qp_max);
    }

    /* qp_used and s are what the frame was encoded with, not later live changes. */
    void update(double bits, bool idr, int qp_used, const settings &s)
    {
        const double budget = static_cast<double>(s.bitrate) / s.fps;
        const double second = static_cast<double>(s.bitrate);
        buf_bits_ = std::clamp(buf_bits_ + bits - budget, -0.5 * second, second);
        last_qp_ = qp_used;
        if (bits <= 0)
        {
            return;
        }
        if (idr)
        {
            const double q0 = bits * std::exp2(qp_used / 6.0);
            idr_q0_bits_ = idr_q0_bits_ > 0 ? idr_q0_bits_ + k_ema * (q0 - idr_q0_bits_) : q0;
            idr_last_q0_bits_ = q0;
        }
        else
        {
            /* A frame still above the common QP after a limited IDR: its size at the common QP. */
            const double b = bits * std::exp2((qp_used - qp_) / 6.0);
            p_bits_ = p_bits_ > 0 ? p_bits_ + k_ema * (b - p_bits_) : b;
        }
        const int g = std::max(s.gop, 1);
        if (idr_q0_bits_ <= 0 || (g > 1 && p_bits_ <= 0))
        {
            return;
        }
        const double idr_bits = idr_q0_bits_ * std::exp2(-idr_qp(s) / 6.0);
        const double mean = (idr_bits + (g - 1) * p_bits_) / g;
        const double target = std::max(budget - buf_bits_ / (s.fps * k_repay_s), 0.25 * budget);
        const double step = k_gain * 6.0 * std::log2(mean / target);
        const int    d = std::clamp(static_cast<int>(std::lround(step)), -k_max_step, k_max_step);
        qp_ = std::clamp(qp_ + d, s.qp_min, s.qp_max);
    }

private:
    /* Buffered bits are repaid over this long; the buffer is clamped to [-0.5, +1] s of bitrate. */
    static constexpr double k_repay_s = 0.5;
    /* A P frame's size also depends on its reference's QP, so a full per-frame correction rings
     * at a 4-frame period; filter the size and move a quarter of the way, one QP per frame at
     * most. IDR sizes use the same filter, sampled once per GOP. */
    static constexpr double k_ema = 0.25;
    static constexpr double k_gain = 0.25;
    static constexpr int    k_max_step = 1;

    /* The common QP, or the higher one that keeps the IDR within the limit. The last IDR counts
     * at full weight when it was the larger: the filter would take several GOPs to follow. */
    [[nodiscard]] int idr_qp(const settings &s) const
    {
        const double q0 = std::max(idr_q0_bits_, idr_last_q0_bits_);
        if (s.idr_max <= 0 || q0 <= 0)
        {
            return qp_;
        }
        const double limit = static_cast<double>(s.idr_max) * s.bitrate / s.fps;
        const int    need = static_cast<int>(std::ceil(6.0 * std::log2(q0 / limit)));
        return std::clamp(std::max(qp_, need), s.qp_min, s.qp_max);
    }

    int    qp_ = 0;
    int    last_qp_ = 0;          /* QP of the last frame */
    double buf_bits_ = 0;         /* coded bits minus budget, clamped */
    double p_bits_ = 0;           /* filtered P-frame size */
    double idr_q0_bits_ = 0;      /* filtered IDR size, scaled to QP 0 */
    double idr_last_q0_bits_ = 0; /* the last IDR's */
};

}  // namespace vstreamer

#endif  // VSTREAMER_COMPONENTS_H264_FRAME_RC_HPP
