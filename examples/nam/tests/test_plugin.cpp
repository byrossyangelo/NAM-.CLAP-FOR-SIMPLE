// End-to-end test of the plugin's Dsp (loader thread, 44.1k <-> 48k path, model swap), no CLAP host needed.
#include "../nam_plugin.cpp"
#include <cstdio>
using namespace mpcs::fx;
int main() {
    g_namPluginPath = "/tmp/pt/NeuralAmpModeler.clap";
    const EffectDef& d = mpcs_effect_nam();
    std::printf("params: %zu, models listed: %zu (", d.params.size(), d.params[0].choices.size());
    for (auto& c : d.params[0].choices) std::printf("%s ", c.c_str());
    std::printf(")\n");
    auto dsp = d.make(); dsp->prepare(44100.0f);
    std::vector<float> p; for (auto& q : d.params) p.push_back(q.def);
    p[0] = 1;                                           // b_identity (sorted after a_lstm)
    Ctx c; c.sr = 44100;
    dsp->set(p.data(), c);
    const int B = 128, N = (44100 * 2 / B) * B;
    std::vector<float> L(N), R(N), x(N);
    for (int i = 0; i < N; ++i) x[i] = 0.4f * std::sin(2 * M_PI * 1000.0 * i / 44100.0);
    L = x; R = x;
    // let the loader finish while feeding audio (dry until the model is ready)
    int firstWet = -1;
    for (int s = 0; s < N; s += B) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        dsp->process(&L[s], &R[s], B, c);
        if (firstWet < 0 && std::fabs(L[s + B - 1] - x[s + B - 1]) > 1e-4f) firstWet = s;
    }
    // measure delay + gain over the last second
    int bestLag = 0; double best = -1e9;
    for (int lag = 0; lag < 200; ++lag) { double a = 0; for (int i = N - 44100; i < N; ++i) a += (double)L[i] * x[i - lag]; if (a > best) { best = a; bestLag = lag; } }
    double e = 0, ex = 0; for (int i = N - 44100; i < N; ++i) { const double r = L[i] - x[i - bestLag]; e += r * r; ex += (double)x[i] * x[i]; }
    std::printf("model went live at sample %d; identity model: delay %d samples (%.2f ms), error vs delayed input %.1f dB, L==R: %s\n",
                firstWet, bestLag, 1000.0 * bestLag / 44100, 10 * std::log10(e / ex + 1e-20), L == R ? "yes" : "NO");
    // swap to the LSTM live
    p[0] = 0; dsp->set(p.data(), c);
    bool finite = true; float mx = 0;
    for (int s = 0; s + B <= 44100; s += B) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        std::vector<float> a(x.begin() + s, x.begin() + s + B), b = a; dsp->process(a.data(), b.data(), B, c);
        for (float v : a) { if (!std::isfinite(v)) finite = false; mx = std::max(mx, std::fabs(v)); }
    }
    std::printf("swap to LSTM: output finite=%d, peak %.3f\n", finite, mx);
    // gate / EQ / bypass paths run
    p[3] = -50; p[4] = 6; p[5] = -4; p[6] = 3; p[7] = 1; dsp->set(p.data(), c);
    std::vector<float> a(x.begin(), x.begin() + B), b = a; dsp->process(a.data(), b.data(), B, c);
    std::printf("gate+EQ+normalize ran, first out %.4f\n", a[B - 1]);
    return 0;
}
