// Test / benchmark harness for nam_core.h (not part of the plugin).
//   test_nam run   MODEL.nam IN.f32 OUT.f32 [seed]   run the model over IN in random block sizes
//   test_nam bench MODEL.nam [seconds]               time it (audio seconds per wall second)
//   test_nam tanh                                    error of fastTanh
//   test_nam resample                                resampler gain / alias / latency checks
#include "../nam_core.h"
#include "../nam_resampler.h"
#include <chrono>
#include <ctime>
#include <cstdio>
#include <fstream>
#include <random>
#include <sstream>

static std::string slurp(const char* p) { std::ifstream f(p, std::ios::binary); std::stringstream s; s << f.rdbuf(); return s.str(); }

int main(int argc, char** argv) {
    if (argc < 2) return 2;
    const std::string cmd = argv[1];
    if (cmd == "tanh") {
        double mx = 0, at = 0;
        for (double x = -8; x <= 8; x += 1e-4) { const double e = std::fabs(nam::fastTanh((float)x) - std::tanh(x)); if (e > mx) { mx = e; at = x; } }
        std::printf("fastTanh max abs error %.3g at x=%.3f\n", mx, at);
        return mx < 1e-3 ? 0 : 1;
    }
    if (cmd == "resample") {
        int bad = 0;
        const double hostSr = 44100, mSr = 48000;
        nam::Resampler up, dn; up.init(hostSr, mSr, 256); dn.init(mSr, hostSr, 300);
        auto roundtrip = [&](double f, double& gainDb, int& lag) {
            const int N = 44100; std::vector<float> x(N), y; std::vector<float> a(400), b(400);
            for (int i = 0; i < N; ++i) x[i] = (float)(0.5 * std::sin(2 * M_PI * f * i / hostSr));
            up.reset(); dn.reset();
            for (int s = 0; s < N; s += 256) {
                const int m = std::min(256, N - s);
                const int k = up.process(&x[s], m, a.data(), 400);
                const int j = dn.process(a.data(), k, b.data(), 400);
                y.insert(y.end(), b.begin(), b.begin() + j);
            }
            // gain: rms of the settled second half; lag: best integer shift by cross-correlation
            double ex = 0, ey = 0; const int h0 = (int)y.size() / 2;
            for (int i = h0; i < (int)y.size(); ++i) ey += (double)y[i] * y[i];
            for (int i = h0; i < (int)y.size(); ++i) ex += (double)x[i] * x[i];
            gainDb = 10 * std::log10(ey / ex);
            double best = -1; lag = 0;
            for (int L = 0; L < 120; ++L) { double c = 0; for (int i = h0; i < (int)y.size() - 1; ++i) c += (double)y[i] * x[i - L]; if (c > best) { best = c; lag = L; } }
        };
        for (double f : { 100.0, 1000.0, 5000.0, 10000.0, 16000.0, 19000.0 }) {
            double g; int lag; roundtrip(f, g, lag);
            std::printf("round trip %6.0f Hz: gain %+.3f dB, delay %d samples\n", f, g, lag);
            if (f <= 16000 && std::fabs(g) > 0.1) ++bad;
        }
        // aliasing: a 23 kHz tone at 48k must not come back as a ~21 kHz tone at 44.1k
        { nam::Resampler d2; d2.init(48000, 44100, 300);
          std::vector<float> x(48000), y; std::vector<float> b(400);
          for (int i = 0; i < 48000; ++i) x[i] = (float)(0.5 * std::sin(2 * M_PI * 23500.0 * i / 48000));
          for (int s = 0; s < 48000; s += 256) { const int m = std::min(256, 48000 - s); const int j = d2.process(&x[s], m, b.data(), 400); y.insert(y.end(), b.begin(), b.begin() + j); }
          double e = 0; for (size_t i = y.size() / 2; i < y.size(); ++i) e += (double)y[i] * y[i]; e = 10 * std::log10(e / (y.size() / 2) / 0.125);
          std::printf("23.5 kHz tone through 48k -> 44.1k: %.1f dB relative to full scale tone (alias)\n", e);
          if (e > -40) ++bad; }
        return bad ? 1 : 0;
    }
    if (argc < 3) return 2;
    const std::string data = slurp(argv[2]);
    std::string err;
    auto t0 = std::chrono::steady_clock::now();
    auto net = nam::loadModel(data.data(), data.size(), err);
    const double loadMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    if (!net) { std::fprintf(stderr, "load failed: %s\n", err.c_str()); return 3; }
    if (cmd == "bench") {
        const double secs = argc > 3 ? std::atof(argv[3]) : 5.0;
        const int N = (int)(secs * net->sampleRate);
        std::vector<float> x((size_t)N), y((size_t)N); std::mt19937 g(1); std::normal_distribution<float> nd(0, 0.1f);
        for (auto& v : x) v = nd(g);
        // CPU time, not wall time: a shared / throttled machine stretches wall time but not what the code costs.
        auto t1 = std::chrono::steady_clock::now(); const std::clock_t c1 = std::clock();
        for (int s = 0; s < N; s += 128) net->process(&x[(size_t)s], &y[(size_t)s], std::min(128, N - s));
        const double cpu = (double)(std::clock() - c1) / CLOCKS_PER_SEC;
        const double wall = std::chrono::duration<double>(std::chrono::steady_clock::now() - t1).count();
        std::printf("%s: %s rf=%d sr=%.0f  load %.1f ms  |  %.1f s of audio: CPU %.3f s (%.1f%% of a core), wall %.3f s\n",
                    argv[2], net->architecture.c_str(), net->receptiveField, net->sampleRate, loadMs, secs, cpu, 100.0 * cpu / secs, wall);
        return 0;
    }
    if (cmd == "run" && argc >= 5) {
        const std::string in = slurp(argv[3]);
        const size_t n = in.size() / 4;
        std::vector<float> x(n), y(n);
        std::memcpy(x.data(), in.data(), n * 4);
        std::mt19937 g(argc > 5 ? std::atoi(argv[5]) : 7);
        for (size_t s = 0; s < n;) {
            const size_t m = std::min<size_t>(n - s, 1 + g() % 300);     // 1..300 frames, so n % 16 != 0 happens a lot
            net->process(&x[s], &y[s], (int)m); s += m;
        }
        std::ofstream(argv[4], std::ios::binary).write((const char*)y.data(), (std::streamsize)(n * 4));
        return 0;
    }
    return 2;
}
