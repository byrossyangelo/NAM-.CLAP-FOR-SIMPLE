#!/usr/bin/env python3
"""Builds random .nam models and a numpy reference output for each.

The reference follows nam/models/wavenet/_layer_array.py, recurrent.py and
linear.py (offline, whole signal at once, causal zero padding), and writes the
weights in the same order those files export them. It shares no code with the
C++ engine, so agreement means both read the format the same way.

Usage: gen_ref.py OUTDIR
"""
import json, sys, os
import numpy as np

rng = np.random.default_rng(1234)

def act(cfg, x):
    name = cfg if isinstance(cfg, str) else cfg.get("type") or cfg.get("name")
    if name == "Tanh": return np.tanh(x)
    if name == "ReLU": return np.maximum(x, 0)
    if name == "LeakyReLU":
        s = 0.01 if isinstance(cfg, str) else cfg.get("negative_slope", 0.01)
        return np.where(x > 0, x, s * x)
    if name == "Sigmoid": return 1 / (1 + np.exp(-x))
    if name == "SiLU": return x / (1 + np.exp(-x))
    if name == "Softsign": return x / (1 + np.abs(x))
    if name == "Hardtanh": return np.clip(x, cfg.get("min_val", -1), cfg.get("max_val", 1))
    raise ValueError(name)

def rw(*shape, scale=None):
    fan = int(np.prod(shape[1:])) if len(shape) > 1 else 1
    s = (scale if scale is not None else 0.7) / np.sqrt(max(fan, 1))
    return (rng.standard_normal(shape) * s).astype(np.float32)

def conv(x, W, dil):            # x (Cin,T), W (Cout,Cin,K) -> (Cout,T), causal
    Co, Ci, K = W.shape
    T = x.shape[1]
    y = np.zeros((Co, T), np.float64)
    for k in range(K):
        sh = (K - 1 - k) * dil
        xs = np.zeros_like(x, dtype=np.float64)
        if sh < T: xs[:, sh:] = x[:, :T - sh]
        y += W[:, :, k].astype(np.float64) @ xs
    return y

def make_wavenet(arrays, head_scale=0.8, old_style=False):
    """arrays: list of dicts. Returns (config, weights list, forward fn)."""
    cfg_layers, weights, params = [], [], []
    prev_head = None
    for ai, a in enumerate(arrays):
        ch, cc = a["channels"], 1
        bott = a.get("bottleneck", ch)
        inch = 1 if ai == 0 else arrays[ai - 1]["channels"]
        dil = a["dilations"]; nl = len(dil)
        ks = a["kernel_sizes"] if isinstance(a["kernel_sizes"], list) else [a["kernel_sizes"]] * nl
        gm = a.get("gating", "none")
        acts = a["activation"] if isinstance(a["activation"], list) else [a["activation"]] * nl
        sec = a.get("secondary", "Sigmoid")
        has1 = a.get("layer1x1", True); hh = a.get("head1x1", None)   # None or out_channels
        hout = hh if hh else bott
        headOut = a["head_out"]; hbias = a["head_bias"]; hk = a.get("head_k", 1)
        mid = 2 * bott if gm != "none" else bott
        P = {"ch": ch, "bott": bott, "inch": inch, "dil": dil, "ks": ks, "gm": gm, "acts": acts, "sec": sec,
             "has1": has1, "hh": hh, "hout": hout, "headOut": headOut, "hbias": hbias, "hk": hk, "layers": []}
        Wr = rw(ch, inch, 1); weights += list(Wr.flatten()); P["Wr"] = Wr
        for li in range(nl):
            L = {}
            L["Wc"] = rw(mid, ch, ks[li]); L["bc"] = rw(mid, scale=0.3)
            L["Wm"] = rw(mid, cc, 1, scale=0.5)
            weights += list(L["Wc"].flatten()) + list(L["bc"]) + list(L["Wm"].flatten())
            if has1:
                L["W1"] = rw(ch, bott, 1); L["b1"] = rw(ch, scale=0.2)
                weights += list(L["W1"].flatten()) + list(L["b1"])
            if hh:
                L["Wh"] = rw(hh, bott, 1); L["bh"] = rw(hh, scale=0.2)
                weights += list(L["Wh"].flatten()) + list(L["bh"])
            P["layers"].append(L)
        P["Whd"] = rw(headOut, hout, hk); weights += list(P["Whd"].flatten())
        if hbias:
            P["bhd"] = rw(headOut, scale=0.2); weights += list(P["bhd"])
        if prev_head is not None: assert prev_head == hout
        prev_head = headOut
        params.append(P)

        c = {"input_size": inch, "condition_size": cc, "channels": ch, "dilations": dil}
        if old_style:
            c.update({"kernel_size": ks[0], "activation": acts[0], "gated": gm == "gated",
                      "head_size": headOut, "head_bias": hbias})
        else:
            c.update({"kernel_sizes": ks, "activation": acts, "bottleneck": bott,
                      "head": {"out_channels": headOut, "kernel_size": hk, "bias": hbias},
                      "layer1x1": {"active": has1, "groups": 1},
                      "head1x1": {"active": bool(hh), "out_channels": hh or 1, "groups": 1},
                      "groups_input": 1, "groups_input_mixin": 1,
                      "gating_mode": [gm] * nl,
                      "secondary_activation": [sec if gm != "none" else None] * nl,
                      "slimmable": None})
        cfg_layers.append(c)
    weights.append(head_scale)
    config = {"layers": cfg_layers, "head": None, "head_scale": head_scale}

    def forward(x):
        x = x[None, :].astype(np.float64); c = x; headin = None; y = x
        for P in params:
            y = conv(y, P["Wr"], 1)
            hacc = None if headin is None else headin
            for li, L in enumerate(P["layers"]):
                d = P["dil"][li]
                z = conv(y, L["Wc"], d) + L["bc"][:, None] + conv(c, L["Wm"], 1)
                a_ = P["acts"][li]; b = P["bott"]
                if P["gm"] == "none":
                    post = act(a_, z)
                elif P["gm"] == "gated":
                    post = act(a_, z[:b]) * act(P["sec"], z[b:])
                else:
                    bl = act(P["sec"], z[b:]); post = bl * act(a_, z[:b]) + (1 - bl) * z[:b]
                lo = post
                if P["has1"]: lo = conv(post, L["W1"], 1) + L["b1"][:, None]
                ho = post
                if P["hh"]: ho = conv(post, L["Wh"], 1) + L["bh"][:, None]
                hacc = ho if hacc is None else hacc + ho
                y = y + lo
            h = conv(hacc, P["Whd"], 1)   # (causal conv over the head history; kernel hk)
            if P["hbias"]: h = h + P["bhd"][:, None]
            headin = h
        return (head_scale * headin)[0]
    return config, [float(w) for w in weights], forward

def rf_wavenet(arrays):
    r = 1
    for a in arrays:
        ks = a["kernel_sizes"] if isinstance(a["kernel_sizes"], list) else [a["kernel_sizes"]] * len(a["dilations"])
        r += sum((k - 1) * d for k, d in zip(ks, a["dilations"])) + a.get("head_k", 1) - 1
    return r

def make_lstm(H, L):
    ws, cells = [], []
    for l in range(L):
        inn = 1 if l == 0 else H
        W = rw(4 * H, inn + H, scale=0.9); b = rw(4 * H, scale=0.3)
        h0 = rw(H, scale=0.2); c0 = rw(H, scale=0.2)
        ws += list(W.flatten()) + list(b) + list(h0) + list(c0)
        cells.append((W, b, h0, c0, inn))
    hw = rw(H, scale=0.8); hb = np.float32(0.1)
    ws += list(hw) + [float(hb)]
    def forward(x, prewarm):
        sig = lambda v: 1 / (1 + np.exp(-v))
        hs = [c[2].astype(np.float64).copy() for c in cells]; cs = [c[3].astype(np.float64).copy() for c in cells]
        out = np.zeros(len(x))
        seq = np.concatenate([np.zeros(prewarm), x])
        for t, xv in enumerate(seq):
            v = np.array([xv], np.float64)
            for l, (W, b, _, _, inn) in enumerate(cells):
                z = W.astype(np.float64) @ np.concatenate([v, hs[l]]) + b
                i, f, g, o = z[:H], z[H:2*H], z[2*H:3*H], z[3*H:]
                cs[l] = sig(f) * cs[l] + sig(i) * np.tanh(g); hs[l] = sig(o) * np.tanh(cs[l]); v = hs[l]
            if t >= prewarm: out[t - prewarm] = hw.astype(np.float64) @ v + float(hb)
        return out
    return {"input_size": 1, "hidden_size": H, "num_layers": L}, [float(w) for w in ws], forward

def main(out):
    os.makedirs(out, exist_ok=True)
    T = 6000
    t = np.arange(T)
    x = (0.5 * np.sin(2 * np.pi * 220 * t / 48000) * (1 + np.sin(2 * np.pi * 3 * t / 48000)) + 0.05 * rng.standard_normal(T)).astype(np.float32)
    x[2000:2010] = 0.9; x[3500:3600] *= 0.0
    cases = {}

    A = [dict(channels=8, dilations=[1, 2, 4, 8], kernel_sizes=3, activation="Tanh", head_out=4, head_bias=False),
         dict(channels=4, dilations=[1, 2, 4], kernel_sizes=3, activation="Tanh", head_out=1, head_bias=True)]
    cases["classic_old_keys"] = ("WaveNet", make_wavenet(A, old_style=True), rf_wavenet(A) + 256)

    B = [dict(channels=6, bottleneck=3, dilations=[1, 3, 9, 27], kernel_sizes=3, activation="Tanh", gating="gated", head1x1=5, head_out=3, head_bias=True),
         dict(channels=4, bottleneck=3, dilations=[1, 2], kernel_sizes=2, activation="Tanh", gating="gated", head1x1=3, head_out=1, head_bias=False)]
    cases["gated_head1x1_bottleneck"] = ("WaveNet", make_wavenet(B), rf_wavenet(B) + 256)

    C = [dict(channels=5, dilations=[1, 2, 4], kernel_sizes=[3, 2, 3], activation=[{"type": "LeakyReLU", "negative_slope": 0.1}, "Tanh", {"type": "LeakyReLU", "negative_slope": 0.2}],
              gating="blended", secondary="Sigmoid", head_out=1, head_bias=True)]
    cases["blended_leaky_mixed_k"] = ("WaveNet", make_wavenet(C), rf_wavenet(C) + 256)

    D = [dict(channels=4, bottleneck=4, dilations=[1, 2], kernel_sizes=3, activation="SiLU", layer1x1=False, head_out=1, head_bias=True)]
    cases["no_layer1x1_silu"] = ("WaveNet", make_wavenet(D), rf_wavenet(D) + 256)

    E = [dict(channels=11, dilations=[1, 2, 4, 8, 16, 32], kernel_sizes=3, activation="ReLU", head_out=1, head_bias=True)]   # odd channel count: kernel remainders
    cases["odd_channels_relu"] = ("WaveNet", make_wavenet(E), rf_wavenet(E) + 256)

    F = [dict(channels=6, dilations=[1, 2, 4], kernel_sizes=3, activation="Tanh", head_out=4, head_bias=True, head_k=5),
         dict(channels=4, bottleneck=4, dilations=[1, 3], kernel_sizes=2, activation="ReLU", head_out=1, head_bias=True, head_k=3)]
    cases["head_kernel_gt1"] = ("WaveNet", make_wavenet(F), rf_wavenet(F) + 256)

    cfg, w, fwd = make_lstm(8, 2)
    cases["lstm"] = ("LSTM", (cfg, w, None), 1)
    lstm_fwd = fwd

    R = 12
    lw = rng.standard_normal(R).astype(np.float32) * 0.3; lb = 0.05
    cases["linear"] = ("Linear", ({"receptive_field": R, "bias": True}, [float(v) for v in lw] + [lb], None), R)

    manifest = {}
    x.tofile(os.path.join(out, "input.f32"))
    for name, (arch, (cfg, w, fwd), pre) in cases.items():
        nam = {"version": "0.7.0", "metadata": {"name": name, "loudness": -12.5}, "architecture": arch, "config": cfg, "weights": w, "sample_rate": 48000}
        json.dump(nam, open(os.path.join(out, name + ".nam"), "w"))
        if arch == "WaveNet":
            full = np.concatenate([np.zeros(pre), x]); ref = fwd(full)[pre:]
        elif arch == "LSTM":
            ref = lstm_fwd(x.astype(np.float64), 4 * 64 + 64)
        else:
            full = np.concatenate([np.zeros(R), x.astype(np.float64)])
            ref = np.convolve(full, lw.astype(np.float64))[R:R + T] + lb
        ref.astype(np.float32).tofile(os.path.join(out, name + ".ref.f32"))
        manifest[name] = {"n": T, "weights": len(w)}
    json.dump(manifest, open(os.path.join(out, "manifest.json"), "w"))
    print("wrote", len(cases), "models to", out)

if __name__ == "__main__":
    main(sys.argv[1])
