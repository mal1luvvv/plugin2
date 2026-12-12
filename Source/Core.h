// Plain C++ DSP core (no JUCE): BPM, key, onsets, pitch shift. Unit-tested in tests/core_tests.cpp
#pragma once
#include <vector>
#include <complex>
#include <cmath>
#include <algorithm>
#include <cstddef>
#include <functional>

namespace core
{
    constexpr double kPi = 3.14159265358979323846;

    // ---------------------------------------------------------------- FFT (radix-2, in place)
    inline void fft (std::vector<std::complex<float>>& a)
    {
        const size_t n = a.size();
        for (size_t i = 1, j = 0; i < n; ++i)
        {
            size_t bit = n >> 1;
            for (; j & bit; bit >>= 1) j ^= bit;
            j ^= bit;
            if (i < j) std::swap (a[i], a[j]);
        }
        for (size_t len = 2; len <= n; len <<= 1)
        {
            const double ang = -2.0 * kPi / (double) len;
            const std::complex<float> wl ((float) std::cos (ang), (float) std::sin (ang));
            for (size_t i = 0; i < n; i += len)
            {
                std::complex<float> w (1.0f, 0.0f);
                for (size_t k = 0; k < len / 2; ++k)
                {
                    auto u = a[i + k], v = a[i + k + len / 2] * w;
                    a[i + k] = u + v; a[i + k + len / 2] = u - v;
                    w *= wl;
                }
            }
        }
    }

    // ---------------------------------------------------------------- onset envelope
    inline std::vector<float> onsetEnvelope (const std::vector<float>& x, int hop = 512, int win = 1024)
    {
        std::vector<float> env;
        if ((int) x.size() < win * 4) return env;
        const int frames = ((int) x.size() - win) / hop;
        env.assign ((size_t) frames, 0.0f);
        float prev = 0.0f;
        for (int f = 0; f < frames; ++f)
        {
            double s = 0.0;
            const float* p = x.data() + (size_t) f * (size_t) hop;
            for (int i = 0; i < win; ++i) s += (double) p[i] * p[i];
            float e = std::sqrt ((float) (s / win));
            env[(size_t) f] = std::max (0.0f, e - prev);
            prev = e;
        }
        return env;
    }

    // ---------------------------------------------------------------- BPM
    inline double detectBpm (const std::vector<float>& mono, double sr)
    {
        const int hop = 256;
        const size_t maxSamples = (size_t) (sr * 120.0);
        std::vector<float> x (mono.begin(), mono.begin() + (long) std::min (mono.size(), maxSamples));
        auto env = onsetEnvelope (x, hop, 1024);
        if (env.size() < 200) return 0.0;

        double mean = 0; for (auto v : env) mean += v; mean /= (double) env.size();
        for (auto& v : env) v -= (float) mean;

        const double fps = sr / hop;
        auto at = [&] (double pos) -> double
        {
            int i = (int) pos; if (i < 0 || i + 1 >= (int) env.size()) return 0.0;
            double fr = pos - i; return env[(size_t) i] * (1.0 - fr) + env[(size_t) i + 1] * fr;
        };
        auto score = [&] (double lag)
        {
            double s = 0; const int n = (int) env.size() - (int) lag - 1;
            if (n <= 0) return 0.0;
            for (int i = 0; i < n; ++i) s += env[(size_t) i] * at (i + lag);
            return s / n;
        };

        double bestBpm = 0, best = -1e30;
        for (double bpm = 70.0; bpm <= 180.0; bpm += 0.25)
        {
            double lag = 60.0 * fps / bpm;
            double sc = score (lag) + 0.5 * score (lag * 2.0);
            if (sc > best) { best = sc; bestBpm = bpm; }
        }
        return bestBpm;
    }

    // ---------------------------------------------------------------- key
    struct KeyResult { int root = -1; bool minor = false; };

    inline KeyResult detectKey (const std::vector<float>& mono, double sr)
    {
        KeyResult r;
        constexpr int N = 8192, hop = N / 2;
        if ((int) mono.size() < N * 2) return r;

        std::vector<float> win ((size_t) N);
        for (int i = 0; i < N; ++i) win[(size_t) i] = (float) (0.5 - 0.5 * std::cos (2.0 * kPi * i / (N - 1)));

        double chroma[12] = {};
        const size_t span = (size_t) (sr * 90);
        size_t start = mono.size() > span ? (mono.size() - span) / 2 : 0;
        size_t end = std::min (mono.size(), start + span);
        std::vector<std::complex<float>> buf ((size_t) N);

        for (size_t pos = start; pos + N < end; pos += (size_t) hop)
        {
            for (int i = 0; i < N; ++i) buf[(size_t) i] = { mono[pos + (size_t) i] * win[(size_t) i], 0.0f };
            fft (buf);
            for (int k = 1; k < N / 2; ++k)
            {
                double f = k * sr / N;
                if (f < 65.0 || f > 2100.0) continue;
                double mag = std::abs (buf[(size_t) k]);
                double midi = 69.0 + 12.0 * std::log2 (f / 440.0);
                int pc = ((int) std::lround (midi) % 12 + 12) % 12;
                chroma[pc] += std::log1p (mag);
            }
        }

        static const double maj[12] = { 6.35,2.23,3.48,2.33,4.38,4.09,2.52,5.19,2.39,3.66,2.29,2.88 };
        static const double mnr[12] = { 6.33,2.68,3.52,5.38,2.60,3.53,2.54,4.75,3.98,2.69,3.34,3.17 };
        auto corr = [&] (const double* prof, int rot)
        {
            double mc = 0, mp = 0; for (int i = 0; i < 12; ++i) { mc += chroma[i]; mp += prof[i]; }
            mc /= 12; mp /= 12; double num = 0, dc = 0, dp = 0;
            for (int i = 0; i < 12; ++i)
            {
                double c = chroma[(i + rot) % 12] - mc, p = prof[i] - mp;
                num += c * p; dc += c * c; dp += p * p;
            }
            return num / std::sqrt (dc * dp + 1e-12);
        };
        double best = -2;
        for (int rot = 0; rot < 12; ++rot)
        {
            double a = corr (maj, rot), b = corr (mnr, rot);
            if (a > best) { best = a; r.root = rot; r.minor = false; }
            if (b > best) { best = b; r.root = rot; r.minor = true; }
        }
        return r;
    }

    // ---------------------------------------------------------------- onsets (slice starts, first is always 0)
    inline std::vector<int> detectOnsets (const std::vector<float>& mono, double sr, float sensitivity)
    {
        const int hop = 512;
        std::vector<int> out { 0 };
        auto env = onsetEnvelope (mono, hop);
        if (env.empty()) return out;

        double mean = 0, var = 0; for (auto v : env) mean += v; mean /= (double) env.size();
        for (auto v : env) var += (v - mean) * (v - mean);
        double sd = std::sqrt (var / (double) env.size());
        double thr = mean + (3.0 - 2.5 * (double) sensitivity) * sd;
        int minGap = (int) (0.12 * sr / hop), last = -minGap;

        for (int i = 2; i + 2 < (int) env.size(); ++i)
        {
            bool peak = env[(size_t) i] > thr && env[(size_t) i] >= env[(size_t) i - 1] && env[(size_t) i] > env[(size_t) i + 1];
            if (peak && i - last >= minGap) { out.push_back (std::max (0, i - 1) * hop); last = i; }
        }
        return out;
    }

    // ---------------------------------------------------------------- pitch shift keeping duration
    // WSOLA time-stretch by r = 2^(semis/12), then resample by r back to the original length.
    // channels: planar data, all the same length. Output has the same length as the input.
    inline std::vector<std::vector<float>> pitchShift (const std::vector<std::vector<float>>& in, double semis,
                                                       const std::function<bool()>& cancelled = {})
    {
        if (cancelled && cancelled()) return {};
        if (in.empty()) return in;
        const int ch = (int) in.size(), n = (int) in[0].size();
        if (std::abs (semis) < 1.0e-6 || n < 8192) return in;

        const double r = std::pow (2.0, semis / 12.0);
        const int N = 2048, Hs = N / 2, L = 512, tol = 384, dec = 4;
        const double Ha = Hs / r;

        std::vector<float> mono ((size_t) n, 0.0f);
        for (int c = 0; c < ch; ++c)
            for (int i = 0; i < n; ++i) mono[(size_t) i] += in[(size_t) c][(size_t) i] / (float) ch;

        auto getM = [&] (int i) -> float { return (i >= 0 && i < n) ? mono[(size_t) i] : 0.0f; };

        std::vector<float> w ((size_t) N);
        for (int i = 0; i < N; ++i) w[(size_t) i] = (float) (0.5 - 0.5 * std::cos (2.0 * kPi * i / N));

        const int outLen = (int) (n * r) + 2 * N;
        std::vector<std::vector<float>> st ((size_t) ch, std::vector<float> ((size_t) outLen, 0.0f));

        auto addFrame = [&] (int inPos, int outPos)
        {
            for (int c = 0; c < ch; ++c)
            {
                const auto& src = in[(size_t) c]; auto& dst = st[(size_t) c];
                for (int i = 0; i < N; ++i)
                {
                    int ip = inPos + i;
                    float v = (ip >= 0 && ip < n) ? src[(size_t) ip] : 0.0f;
                    dst[(size_t) (outPos + i)] += v * w[(size_t) i];
                }
            }
        };

        // first frame: no fade-in so the start of the sample keeps its attack
        for (int c = 0; c < ch; ++c)
            for (int i = 0; i < Hs; ++i) st[(size_t) c][(size_t) i] += in[(size_t) c][(size_t) i];
        for (int c = 0; c < ch; ++c)
            for (int i = Hs; i < N; ++i) st[(size_t) c][(size_t) i] += in[(size_t) c][(size_t) i] * w[(size_t) i];

        int prevPos = 0;
        int lastOut = 0;
        for (int k = 1;; ++k)
        {
            if (cancelled && cancelled()) return {};
            const int outPos = k * Hs;
            const double nominal = k * Ha;
            if (nominal - tol > n || outPos + N > outLen) break;

            const int tgt = prevPos + Hs;       // natural continuation of the previous frame
            int bestPos = (int) std::lround (nominal);
            double bestScore = -1e30;
            for (int cand = (int) nominal - tol; cand <= (int) nominal + tol; cand += 2)
            {
                double num = 0, en = 1e-9;
                for (int i = 0; i < L; i += dec)
                {
                    float a = getM (tgt + i), b = getM (cand + i);
                    num += (double) a * b; en += (double) b * b;
                }
                double sc = num / std::sqrt (en);
                if (sc > bestScore) { bestScore = sc; bestPos = cand; }
            }
            addFrame (bestPos, outPos);
            prevPos = bestPos;
            lastOut = outPos + N;
        }
        const int stLen = std::max (lastOut, 1);

        // resample by r (cubic Hermite) back to n samples
        std::vector<std::vector<float>> out ((size_t) ch, std::vector<float> ((size_t) n, 0.0f));
        for (int c = 0; c < ch; ++c)
        {
            if (cancelled && cancelled()) return {};
            const auto& s = st[(size_t) c];
            auto g = [&] (int i) -> float { return (i >= 0 && i < stLen) ? s[(size_t) i] : 0.0f; };
            for (int j = 0; j < n; ++j)
            {
                double pos = j * r; int i = (int) pos; float t = (float) (pos - i);
                float y0 = g (i - 1), y1 = g (i), y2 = g (i + 1), y3 = g (i + 2);
                float c1 = 0.5f * (y2 - y0), c2 = y0 - 2.5f * y1 + 2.0f * y2 - 0.5f * y3, c3 = 0.5f * (y3 - y0) + 1.5f * (y1 - y2);
                out[(size_t) c][(size_t) j] = ((c3 * t + c2) * t + c1) * t + y1;
            }
        }
        return out;
    }
}
