#include "../Source/Core.h"
#include <cstdio>
#include <cstdlib>
#include <random>

static int failures = 0;
#define CHECK(cond, msg) do { if (!(cond)) { std::printf ("FAIL: %s\n", msg); ++failures; } else std::printf ("ok:   %s\n", msg); } while (0)

static const double SR = 44100.0;

// drum-like loop: noise burst "kick + hat" on every beat
static std::vector<float> makeBeat (double bpm, double secs)
{
    std::mt19937 rng (1); std::uniform_real_distribution<float> d (-1.f, 1.f);
    std::vector<float> x ((size_t) (SR * secs), 0.0f);
    double beat = 60.0 / bpm * SR;
    for (double p = 0; p < (double) x.size(); p += beat)
        for (int i = 0; i < 6000 && (size_t) (p + i) < x.size(); ++i)
        {
            double e = std::exp (-i / 900.0);
            x[(size_t) p + (size_t) i] += (float) (0.8 * e * std::sin (2 * core::kPi * 60.0 * i / SR) + 0.3 * e * d (rng));
        }
    return x;
}

// chord pad: sustained triads with harmonics
static std::vector<float> makeChord (const std::vector<int>& midiNotes, double secs)
{
    std::vector<float> x ((size_t) (SR * secs), 0.0f);
    for (int m : midiNotes)
    {
        double f = 440.0 * std::pow (2.0, (m - 69) / 12.0);
        for (size_t i = 0; i < x.size(); ++i)
            for (int h = 1; h <= 4; ++h)
                x[i] += (float) (std::sin (2 * core::kPi * f * h * (double) i / SR) / h) * 0.2f;
    }
    return x;
}

static double peakFreq (const std::vector<float>& x, size_t start)
{
    const int N = 16384;
    std::vector<std::complex<float>> b ((size_t) N);
    for (int i = 0; i < N; ++i)
        b[(size_t) i] = { x[start + (size_t) i] * (float) (0.5 - 0.5 * std::cos (2 * core::kPi * i / N)), 0.f };
    core::fft (b);
    int best = 1; float bm = 0;
    for (int k = 1; k < N / 2; ++k) if (std::abs (b[(size_t) k]) > bm) { bm = std::abs (b[(size_t) k]); best = k; }
    return best * SR / N;
}

int main()
{
    // ---- BPM
    for (double bpm : { 72.0, 90.0, 100.0, 110.0, 128.0, 140.0, 150.0, 165.0, 175.0 })
    {
        double got = core::detectBpm (makeBeat (bpm, 40.0), SR);
        char msg[96]; std::snprintf (msg, sizeof msg, "bpm %.0f detected as %.2f", bpm, got);
        CHECK (std::abs (got - bpm) < 1.5, msg);
    }

    // ---- key
    struct K { std::vector<int> notes; int root; bool minor; const char* name; };
    // progressions (midi): A minor: Am Dm Em Am ; C major: C F G C
    auto prog = [&] (std::vector<std::vector<int>> chords)
    {
        std::vector<float> all;
        for (auto& c : chords) { auto p = makeChord (c, 4.0); all.insert (all.end(), p.begin(), p.end()); }
        return all;
    };
    {
        auto r = core::detectKey (prog ({ {57,60,64}, {62,65,69}, {64,67,71}, {57,60,64} }), SR);
        CHECK (r.root == 9 && r.minor, "key A minor");
    }
    {
        auto r = core::detectKey (prog ({ {60,64,67}, {65,69,72}, {67,71,74}, {60,64,67} }), SR);
        CHECK (r.root == 0 && ! r.minor, "key C major");
    }
    {
        auto r = core::detectKey (prog ({ {62,66,69}, {67,71,74}, {69,73,76}, {62,66,69} }), SR);
        CHECK (r.root == 2 && ! r.minor, "key D major");
    }

    // ---- onsets: 8 hits, ~0.5 s apart
    {
        auto sl = core::detectOnsets (makeBeat (120.0, 4.0), SR, 0.5f);
        char msg[96]; std::snprintf (msg, sizeof msg, "onsets: found %d slices (expected 8)", (int) sl.size());
        CHECK ((int) sl.size() >= 7 && (int) sl.size() <= 9, msg);
    }

    // ---- pitch shift: pure tone + stereo, duration preserved
    {
        const size_t n = (size_t) (SR * 3);
        std::vector<float> s (n);
        for (size_t i = 0; i < n; ++i) s[i] = 0.5f * (float) std::sin (2 * core::kPi * 440.0 * (double) i / SR);
        for (double semis : { 3.0, -5.0, 12.0, -12.0 })
        {
            auto out = core::pitchShift ({ s, s }, semis);
            double expect = 440.0 * std::pow (2.0, semis / 12.0);
            double got = peakFreq (out[0], (size_t) (SR * 1.0));
            char msg[128]; std::snprintf (msg, sizeof msg, "pitch %+.0f st: %.1f Hz (expected %.1f)", semis, got, expect);
            CHECK (std::abs (got - expect) < expect * 0.012 + 3.0, msg);
            CHECK (out[0].size() == n && out[1].size() == n, "pitch: length preserved");
            float mx = 0; for (size_t i = (size_t) SR; i < (size_t) (2 * SR); ++i) mx = std::max (mx, std::abs (out[0][i]));
            char m2[96]; std::snprintf (m2, sizeof m2, "pitch %+.0f st: level %.2f (expected ~0.5)", semis, mx);
            CHECK (mx > 0.35f && mx < 0.7f, m2);
        }
        auto same = core::pitchShift ({ s }, 0.0);
        CHECK (same[0] == s, "pitch 0 = untouched");
        int checks = 0;
        auto cancelled = core::pitchShift ({ s }, 3.0, [&] { return ++checks > 2; });
        CHECK (cancelled.empty() && checks == 3, "obsolete pitch render stops mid-work");
    }

    std::printf (failures ? "\n%d TEST(S) FAILED\n" : "\nALL TESTS PASSED\n", failures);
    return failures ? 1 : 0;
}
