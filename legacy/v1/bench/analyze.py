#!/usr/bin/env python3
"""Analyze a Cadence benchmark results folder (PresentMon v1 CSV + paceprobe logs).

Usage: python analyze.py <results_dir> [--json out.json]

Per run it reports:
  present_*   : intervals between Present() calls, i.e. limiter precision
  display_*   : intervals between on-screen frame changes, i.e. what you see
  anim_err_*  : |simulated time step - displayed time step|, i.e. motion smoothness
                (needs paceprobe log; the true judder metric for pacing)
  latency_ms  : paceprobe frame start (input/animation sample) -> photons
"""
import sys, os, re, json, glob
import numpy as np
import pandas as pd


def read_probe(path):
    with open(path) as f:
        head = f.readline()
    m = re.search(r"qpc_freq=(\d+)", head)
    freq = float(m.group(1)) if m else 1e7
    df = pd.read_csv(path, comment="#")
    return df, freq


def read_pm(path):
    df = pd.read_csv(path)
    df.columns = [c.strip() for c in df.columns]
    lower = {c.lower(): c for c in df.columns}
    def col(*names):
        for n in names:
            if n.lower() in lower:
                return lower[n.lower()]
        return None
    out = pd.DataFrame()
    tcol = col("TimeInQPC", "CPUStartQPC")
    if tcol is None:
        raise ValueError(f"{path}: no QPC time column (run PresentMon with --qpc_time)")
    if col("SwapChainAddress"):
        sc = df[col("SwapChainAddress")]
        df = df[sc == sc.value_counts().idxmax()]
    out["t"] = pd.to_numeric(df[tcol], errors="coerce")
    out["until_disp"] = pd.to_numeric(df[col("MsUntilDisplayed")], errors="coerce") if col("MsUntilDisplayed") else np.nan
    out["between_disp"] = pd.to_numeric(df[col("MsBetweenDisplayChange")], errors="coerce") if col("MsBetweenDisplayChange") else np.nan
    out["in_present"] = pd.to_numeric(df[col("MsInPresentAPI")], errors="coerce") if col("MsInPresentAPI") else np.nan
    return out.dropna(subset=["t"]).sort_values("t").reset_index(drop=True)


def interval_stats(iv_ms, target_ms, prefix):
    iv = np.asarray(iv_ms, dtype=float)
    iv = iv[np.isfinite(iv)]
    if len(iv) < 10:
        return {}
    ref = target_ms if target_ms else float(np.mean(iv))
    dev = np.abs(iv - ref)
    d = np.abs(np.diff(iv))
    srt = np.sort(iv)
    return {
        f"{prefix}_mean_ms": float(np.mean(iv)),
        f"{prefix}_sd_ms": float(np.std(iv)),
        f"{prefix}_p99_dev_ms": float(np.percentile(dev, 99)),
        f"{prefix}_p999_dev_ms": float(np.percentile(dev, 99.9)),
        f"{prefix}_max_dev_ms": float(dev.max()),
        f"{prefix}_f2f_mean_ms": float(np.mean(d)) if len(d) else 0.0,
        f"{prefix}_f2f_p99_ms": float(np.percentile(d, 99)) if len(d) else 0.0,
        f"{prefix}_within_0p25": float(np.mean(dev <= 0.25) * 100),
        f"{prefix}_within_1": float(np.mean(dev <= 1.0) * 100),
        f"{prefix}_1pct_low_fps": float(1000.0 / np.mean(srt[-max(1, len(srt) // 100):])),
        f"{prefix}_stutters_per_min": float(np.sum(iv > 1.5 * ref) / (np.sum(iv) / 60000.0)),
    }


def analyze_run(pm_path, probe_path, limiter, fps):
    pm = read_pm(pm_path)
    target_ms = 1000.0 / fps if fps > 0 else None
    res = {"limiter": limiter, "fps": fps, "frames": int(len(pm))}
    freq = 1e7
    probe = None
    if probe_path and os.path.exists(probe_path):
        probe, freq = read_probe(probe_path)
    t = pm["t"].to_numpy(dtype=float)
    dur_s = (t[-1] - t[0]) / freq
    res["avg_fps"] = (len(t) - 1) / dur_s if dur_s > 0 else 0
    res.update(interval_stats(np.diff(t) * 1000.0 / freq, target_ms, "present"))

    disp_mask = pm["until_disp"].notna().to_numpy()
    disp_t = t + pm["until_disp"].fillna(0).to_numpy() * freq / 1000.0
    dt = disp_t[disp_mask]
    res["dropped_pct"] = float((1 - disp_mask.mean()) * 100)
    if len(dt) > 10:
        res.update(interval_stats(np.diff(dt) * 1000.0 / freq, target_ms, "display"))

    if probe is not None and len(probe) > 10:
        call = probe["call_qpc"].to_numpy(dtype=float)
        ret = probe["ret_qpc"].to_numpy(dtype=float)
        sim = probe["sim_qpc"].to_numpy(dtype=float)
        idx = np.searchsorted(call, t, side="right") - 1
        ok = (idx >= 0) & (t <= ret[np.clip(idx, 0, len(ret) - 1)] + 0.0005 * freq)
        res["matched_pct"] = float(ok.mean() * 100)
        m = ok & disp_mask
        if m.sum() > 10:
            s = sim[idx[m]]
            d = disp_t[m]
            ds = np.diff(s) * 1000.0 / freq
            dd = np.diff(d) * 1000.0 / freq
            err = np.abs(ds - dd)
            res["anim_err_mean_ms"] = float(np.mean(err))
            res["anim_err_p99_ms"] = float(np.percentile(err, 99))
            res["anim_err_rms_ms"] = float(np.sqrt(np.mean(err ** 2)))
            lat = (d - s) * 1000.0 / freq
            res["latency_ms"] = float(np.mean(lat))
            res["latency_p99_ms"] = float(np.percentile(lat, 99))
            res.update(interval_stats(ds, target_ms, "start"))
    return res


def main():
    if len(sys.argv) < 2:
        print(__doc__); sys.exit(1)
    d = sys.argv[1]
    rows = []
    for pm_path in sorted(glob.glob(os.path.join(d, "pm_*.csv"))):
        tag = os.path.basename(pm_path)[3:-4]
        limiter, fps = tag.rsplit("_", 1)
        probe_path = os.path.join(d, f"probe_{tag}.csv")
        try:
            rows.append(analyze_run(pm_path, probe_path, limiter, int(fps)))
        except Exception as e:
            print(f"skip {tag}: {e}", file=sys.stderr)
    df = pd.DataFrame(rows).sort_values(["fps", "limiter"])
    df.to_csv(os.path.join(d, "summary.csv"), index=False)
    out = sys.argv[sys.argv.index("--json") + 1] if "--json" in sys.argv else os.path.join(d, "summary.json")
    with open(out, "w") as f:
        json.dump(rows, f, indent=1)
    cols = ["fps", "limiter", "avg_fps", "present_sd_ms", "display_sd_ms", "display_p99_dev_ms",
            "display_within_1", "anim_err_rms_ms", "latency_ms", "dropped_pct"]
    cols = [c for c in cols if c in df.columns]
    with pd.option_context("display.width", 200, "display.max_rows", 500):
        print(df[cols].round(3).to_string(index=False))


if __name__ == "__main__":
    main()
