#!/usr/bin/env python3
"""Regenerate the paper's data figures from the stored results.

    python3 analysis/figures.py            # all three
    python3 analysis/figures.py fig4       # a subset

Fig. 3: Prime+Count accuracy and Cohen's d against the working set (four panel
files and a legend). Fig. 4: position of each platform against the silicon
band. Fig. 5: Flush+Reload accuracy next to the flush gate. PDF and PNG files
are written to analysis/out/. Verdicts and bands come from tables.py, so the
figures and the tables agree.
"""
from __future__ import annotations

import csv
import json
import sys
from pathlib import Path

import matplotlib

matplotlib.use("Agg")
import matplotlib.pyplot as plt  # noqa: E402
import numpy as np  # noqa: E402
from matplotlib.legend_handler import HandlerTuple  # noqa: E402

sys.path.insert(0, str(Path(__file__).resolve().parent))
import tables as T  # noqa: E402

OUT = T.OUT
COL = 3.5  # IEEE column width, inches

# Blue is silicon, green and red are agree / disagree, and each gem5 cache
# geometry keeps one hue in Fig. 4 (violet A53, magenta Stock, aqua A76).
C_SI, C_G, C_L, C_Q, C_N = "#1f77b4", "#2ca02c", "#d62728", "#eb6834", "#7f7f7f"
C_A53G, C_STKG, C_A76G = "#4a3aa7", "#c51b7d", "#1baf7a"
C_SIREF = "#8c8c8c"
BAND = dict(facecolor=(0.122, 0.467, 0.706, 0.22), edgecolor=(0.122, 0.467, 0.706, 0.75), lw=0.8)

SI = T.BOARDS
BOARD_MK = {"rpi3-a53": "o", "imx8mm-a53": "s", "blade3-a55": "^", "blade3-a76": "v"}
BOARD_LB = {"rpi3-a53": "RPi3 A53", "imx8mm-a53": "i.MX8MM A53", "blade3-a55": "RK3588 A55",
            "blade3-a76": "RK3588 A76"}

plt.rcParams.update({
    "font.family": "serif",
    "font.size": 7,
    "axes.titlesize": 7,
    "axes.labelsize": 7,
    "xtick.labelsize": 6,
    "ytick.labelsize": 6,
    "legend.fontsize": 6,
    "legend.frameon": False,
    "axes.grid": True,
    "grid.linestyle": ":",
    "grid.linewidth": 0.5,
    "lines.linewidth": 1.0,
    "lines.markersize": 3.5,
    "axes.spines.top": False,
    "axes.spines.right": False,
    "pdf.fonttype": 42,
})


def save(fig: plt.Figure, name: str, tight: bool = True) -> None:
    """tight=False keeps the figure's own size, so panels set side by side keep aligned axes."""
    OUT.mkdir(exist_ok=True)
    bb = dict(bbox_inches="tight", pad_inches=0.02) if tight else {}
    fig.savefig(OUT / f"{name}.pdf", **bb)
    fig.savefig(OUT / f"{name}.png", dpi=170, **bb)
    plt.close(fig)
    print("wrote", (OUT / name).relative_to(T.ROOT))


def _fit_width(fig: plt.Figure, pad: float = 0.03) -> None:
    """Widen the figure until everything fits, keeping every axes' size in inches."""
    fig.canvas.draw()
    bb = fig.get_tightbbox(fig.canvas.get_renderer())
    w, h = fig.get_size_inches()
    left, right = max(0.0, -bb.x0) + pad, max(0.0, bb.x1 - w) + pad
    if left <= pad and right <= pad:
        return
    boxes = [(ax, ax.get_position()) for ax in fig.axes]
    new_w = w + left + right
    fig.set_size_inches(new_w, h)
    for ax, p in boxes:
        ax.set_position([(p.x0 * w + left) / new_w, p.y0, p.width * w / new_w, p.height])


def _fit_tight_width(fig: plt.Figure, target: float, rounds: int = 4) -> None:
    """Resize the figure until its tight-cropped image is `target` inches wide."""
    for _ in range(rounds):
        fig.canvas.draw()
        bb = fig.get_tightbbox(fig.canvas.get_renderer())
        w, h = fig.get_size_inches()
        fig.set_size_inches(w + (target - 0.04 - bb.width), h)


def _log2_axis(ax: plt.Axes, ticks: list[int]) -> None:
    ax.set_xscale("log", base=2)
    ax.set_xticks(ticks)
    ax.set_xticklabels([str(t) for t in ticks])
    ax.minorticks_off()


# ------------------------------------------------------------------ Fig. 3 ----
Sweep = tuple[list[int], list[float], list[float]]   # working sets (KiB), accuracy (%), Cohen's d


def sweep(folder: str, setup: str) -> Sweep:
    """A Prime+Count working-set sweep stored as <folder>/<kib>/covert-channel/<setup>/aggregate.json."""
    pts = []
    for a in (T.RESULTS / folder).glob(f"*/covert-channel/{setup}/aggregate.json"):
        m = json.loads(a.read_text())["metrics"]
        pts.append((int(a.parents[2].name), m["refill_heldout_acc"]["mean"], m["refill_cohens_d"]["mean"]))
    ws, acc, d = zip(*sorted(pts))
    return list(ws), list(acc), list(d)


def sweep_csv(board: str) -> Sweep:
    """The two A53 boards' sweeps, kept as per-point summaries (silicon-sweeps/<board>.csv)."""
    with (T.RESULTS / "silicon-sweeps" / f"{board}.csv").open() as f:
        rows = list(csv.DictReader(f))
    return ([int(r["working_set_kib"]) for r in rows], [float(r["refill_heldout_acc"]) for r in rows],
            [float(r["refill_cohens_d"]) for r in rows])


def fig3() -> None:
    """Four panel files (accuracy on top, Cohen's d below; in-order left, O3 right) and one legend file.

    Silicon sweeps are grey with a marker at each core's optimum; the blue band is the min-max of the four cores'
    optima. gem5 clean-WB is green and solid, gem5 default red and dashed, dark for the core-matched geometry and
    light for Stock. A dot marks every gem5 point that fits the band."""
    si = {"rpi3-a53": sweep_csv("rpi3-a53"), "imx8mm-a53": sweep_csv("imx8mm-a53"),
          "blade3-a55": sweep("sweep-blade3-ws", "blade3-a55"), "blade3-a76": sweep("sweep-blade3-ws", "blade3-a76")}
    si_of = {"inorder": ["rpi3-a53", "imx8mm-a53", "blade3-a55"], "o3": ["blade3-a76"]}
    # per panel column: (geometry class, default sweep, clean-WB sweep)
    fams = {"inorder": [("matched", sweep("sweep-a53-ws", T.LEG), sweep("sweep-a53-ws", T.CAN)),
                        ("stock", sweep("sweep-stock-ws", T.PMU_SOURCE[T.STK]),
                         sweep("sweep-stock-ws", T.PMU_SOURCE[T.STR]))],
            "o3": [("stock", sweep("sweep-o3-ws", T.PMU_SOURCE[T.O3]), sweep("sweep-o3-ws", T.PMU_SOURCE[T.O3W])),
                   ("matched", sweep("sweep-a76-ws", T.A76D), sweep("sweep-a76-ws", T.A76W))]}
    C_CWB = {"matched": "#1b7837", "stock": "#7fbf7b"}
    C_DEF = {"matched": "#b2182b", "stock": "#ef8a62"}
    DASH = (0, (3, 1.5))
    ALPHA, LW_C, LW_D = 0.65, 0.9, 0.8
    L2_LS = {512: "-.", 1024: (0, (5, 1, 1, 1, 1, 1))}
    # optimum symbols as in Fig. 4 (A53 diamond, O3 Stock star, O3 A76 plus); in-order Stock gets a pentagon
    G5_MK = {("inorder", "matched"): "D", ("inorder", "stock"): "p", ("o3", "stock"): "*", ("o3", "matched"): "P"}
    G5_MS = {("inorder", "matched"): 4.6, ("inorder", "stock"): 5.2, ("o3", "stock"): 7.0, ("o3", "matched"): 5.2}
    g5_d = [v for fl in fams.values() for _g, dflt, cwb in fl for v in list(dflt[2]) + list(cwb[2])]
    YMAX = (104, max(6.8, 1.04 * max(g5_d)))
    band = [(min(p), max(p)) for p in ([max(v[1]) for v in si.values()], [max(v[2]) for v in si.values()])]

    def fits(k: int, y: float) -> bool:
        lo, hi = band[k]
        return y >= lo if k == 0 else lo <= y <= hi

    # The four panels share one axes size so that they line up in a 2x2 grid; y labels on the left column and
    # x labels on the bottom row only; saved untrimmed so the axes keep their positions.
    AW, AH, R, TOP = 1.28, 0.98, 0.05, 0.04
    LM = {"inorder": 0.40, "o3": 0.24}
    BM = {0: 0.15, 1: 0.30}
    names = {(0, "inorder"): "fig3a_inorder_acc", (0, "o3"): "fig3b_o3_acc",
             (1, "inorder"): "fig3c_inorder_d", (1, "o3"): "fig3d_o3_d"}
    for (k, part), name in names.items():
        W, H = LM[part] + AW + R, BM[k] + AH + TOP
        f = plt.figure(figsize=(W, H))
        f.subplots_adjust(left=LM[part] / W, right=1 - R / W, bottom=BM[k] / H, top=1 - TOP / H)
        ax = f.add_subplot()
        ax.axhspan(*band[k], zorder=0, **BAND)
        for l2 in (512, 1024):
            ax.axvline(l2, color="0.35", ls=L2_LS[l2], lw=0.5, zorder=1)
        for b in si_of[part]:
            ws, acc, d = si[b]
            y = acc if k == 0 else d
            ax.plot(ws, y, "-", color=C_SIREF, lw=0.7, alpha=0.7, zorder=2)
            i_opt = int(np.argmax(y))
            y_opt = y[i_opt]
            if y_opt > YMAX[k]:
                ax.plot([ws[i_opt]], [YMAX[k]], BOARD_MK[b], color=C_SI, ms=4.2, mec="white", mew=0.4,
                        zorder=3, clip_on=False)
                ax.text(ws[i_opt] * 1.12, YMAX[k], f"$d$ = {y_opt:.1f}", fontsize=5, color="0.35", ha="left",
                        va="center")
            else:
                ax.plot([ws[i_opt]], [y_opt], BOARD_MK[b], color=C_SI, ms=4.2, mec="white", mew=0.4, zorder=3)
        for geo, dflt, cwb in fams[part]:
            for (xs, acc, d), is_cwb in ((dflt, False), (cwb, True)):
                ys = acc if k == 0 else d
                c = (C_CWB if is_cwb else C_DEF)[geo]
                ax.plot(xs, ys, ls="-" if is_cwb else DASH, color=c, lw=LW_C if is_cwb else LW_D, alpha=ALPHA,
                        zorder=6 if is_cwb else 5)
                pts = [(x, y) for x, y in zip(xs, ys) if fits(k, y)]
                if pts:
                    ax.plot(*zip(*pts), "o", color=c, ms=2.8, mec="white", mew=0.4, ls="none", zorder=7)
                # the configuration's optimum: filled for clean-WB; for default, hollow with a red cross when it
                # lies outside the band, and no symbol when it fits (the line and its dots suffice)
                io = int(np.argmax(ys))
                ok = is_cwb or fits(k, ys[io])
                if not is_cwb and ok:
                    continue
                face = dict(color=c, mec="black", mew=0.4) if ok else dict(mfc="white", mec=c, mew=0.8)
                ax.plot([xs[io]], [ys[io]], G5_MK[(part, geo)], ms=G5_MS[(part, geo)], ls="none", zorder=8, **face)
                if not ok:
                    ax.plot([xs[io]], [ys[io]], "x", color="white", ms=7.0, mew=2.6, ls="none", zorder=9)
                    ax.plot([xs[io]], [ys[io]], "x", color=C_L, ms=6.0, mew=1.4, ls="none", zorder=9.5)
        if k == 0:
            ax.axhline(50, color=C_N, ls="--", lw=0.5)
            ax.set_ylim(40, YMAX[0])
            if part == "inorder":
                ax.text(29, 51, "chance", fontsize=5, color=C_N, ha="left", va="bottom")
                ax.set_ylabel("bits correct (%)")
        else:
            ax.set_ylim(-0.4, YMAX[1])
            ax.set_xlabel("working set (KiB)")
            if part == "inorder":
                ax.set_ylabel("Cohen's $d$")
        _log2_axis(ax, [32, 64, 128, 256, 512, 1024])
        ax.set_xlim(27, 1800)
        ax.tick_params(length=2, pad=1.5)
        if part == "o3":
            ax.tick_params(axis="y", labelleft=False)
        _fit_width(f)
        save(f, name, tight=False)

    H = plt.Line2D
    sil = dict(color=C_SIREF, lw=0.7, alpha=0.7, ms=4.2, mfc=C_SI, mec="white", mew=0.4)
    g5 = dict(lw=LW_C, alpha=ALPHA, mec="black", mew=0.4)
    handles = [H([], [], marker="o", label="RPi3 A53", **sil), H([], [], marker="s", label="i.MX8MM A53", **sil),
               H([], [], marker="^", label="RK3588 A55", **sil), H([], [], marker="v", label="RK3588 A76", **sil),
               plt.Rectangle((0, 0), 1, 1, label="silicon band (4 cores)", **BAND),
               H([], [], color="0.35", ls=L2_LS[512], lw=0.5, label="A53, A76 L2 (512 KiB)"),
               H([], [], color="0.35", ls=L2_LS[1024], lw=0.5, label="Stock L2 (1 MiB)"),
               H([], [], color=C_CWB["matched"], marker="D", ms=4.6, label="A53$\\cdot$clean-WB", **g5),
               H([], [], color=C_CWB["stock"], marker="p", ms=5.2, label="Stock$\\cdot$clean-WB", **g5),
               H([], [], color=C_CWB["stock"], marker="*", ms=7.0, label="O3$\\cdot$Stock$\\cdot$clean-WB", **g5),
               H([], [], color=C_CWB["matched"], marker="P", ms=5.2, label="O3$\\cdot$A76$\\cdot$clean-WB", **g5),
               H([], [], color=C_DEF["matched"], ls=DASH, lw=LW_D, alpha=ALPHA, label="A53, O3$\\cdot$A76: default"),
               H([], [], color=C_DEF["stock"], ls=DASH, lw=LW_D, alpha=ALPHA, label="Stock: default"),
               H([], [], color="0.25", marker="o", ls="none", ms=2.8, mec="white", mew=0.4, label="fits the band"),
               (H([], [], marker="D", mfc="white", mec="0.25", mew=0.8, ms=4.6, ls="none"),
                H([], [], marker="x", color=C_L, ms=6.0, mew=1.4, ls="none"))]   # overlaid: hollow symbol + cross
    labels = [h.get_label() for h in handles[:-1]] + ["default optimum off the band"]
    leg = plt.figure(figsize=(COL, 0.78))
    leg.legend(handles=handles, labels=labels, loc="center", ncol=3, fontsize=5.2, handlelength=2.0,
               columnspacing=0.6, handletextpad=0.4, labelspacing=0.3, frameon=False,
               handler_map={tuple: HandlerTuple(ndivide=1, pad=0)})
    save(leg, "fig3_legend")


# ------------------------------------------------------------------ Fig. 4 ----
def _band_row(ax: plt.Axes, si_vals: dict, lo: float, hi: float, marks: list[tuple],
              xlim: tuple[float, float], log: bool = False, excluded: dict | None = None) -> None:
    """One mechanism: the silicon band, one marker shape per board, the simulators on top."""
    ax.axvspan(lo, hi, ymin=0.15, ymax=0.85, **BAND)
    for b, v in si_vals.items():
        ax.plot([v], [0], BOARD_MK[b], color=C_SI, mec="white", mew=0.4, ms=4.2, zorder=5)
    for b, v in (excluded or {}).items():
        ax.plot([v], [0], BOARD_MK[b], mfc="white", mec=C_SI, ms=4.2, zorder=5)
    for v, style, dy in marks:   # dy separates simulators that coincide
        if v is not None:
            ax.plot([v], [dy], **style, zorder=4)
    ax.set_xlim(*xlim)
    if log:
        ax.set_xscale("log")
    ax.set_ylim(-1, 1)
    ax.set_yticks([])
    ax.grid(axis="y", visible=False)
    ax.spines["left"].set_visible(False)
    ax.tick_params(axis="x", labelsize=5.5, pad=1)


def fig4() -> None:
    """Where each platform lands relative to the silicon band, one row per mechanism, with Table IV's verdicts."""
    G5 = dict(marker="D", color=C_A53G, ms=6, ls="none", mec="black", mew=0.4)
    O3S = dict(marker="*", color=C_STKG, ms=8.5, ls="none", mec="black", mew=0.4)
    A76S = dict(marker="P", color=C_A76G, ms=6.5, ls="none", mec="black", mew=0.4)
    QM = dict(marker="X", color=C_Q, ms=6.5, ls="none", mec="black", mew=0.4)
    o3p, o3t = T.PMU_SOURCE[T.O3W], T.TT_SOURCE[T.O3W]
    fr, er, sh = "flush-reload", "evict-reload", "covert-shmline"
    acc = lambda w, s: T.mean(w, s, "time_heldout_acc")  # noqa: E731
    nsi = lambda s: float(np.mean(T.ns_per_iter(s)))  # noqa: E731
    B = T._bands()
    qsetup: dict[str, str] = {}

    def qbest(key: str, get) -> float | None:
        """The QEMU setup closest to the band, never a host artifact or virtual time."""
        lo, hi, _ = B[key]
        cands = [(q, get(q)) for q in ("qemu-func", "qemu-a53", "qemu-icount")
                 if (key, q) not in T.HOST_ARTIFACT and not (key == "tt" and q == "qemu-icount")]
        cands = [(q, v) for q, v in cands if v is not None]
        if not cands:
            return None

        def dist(v: float) -> float:   # 0 inside (accuracy rows: at or above); else relative to the nearest edge
            if lo <= v <= hi or (key != "tt" and v > hi):
                return 0.0
            return (lo - v) / lo if v < lo else (v - hi) / hi
        q, v = min(cands, key=lambda c: dist(c[1]))
        qsetup[key] = q
        return v

    def qns(q: str) -> float | None:
        v = T.ns_per_iter(q)
        return float(np.mean(v)) if v else None

    # (title, silicon values, band, simulator marks, x limits, log axis, excluded boards, QEMU has no counter)
    rows = [
        ("Prime+Count (% bits correct)", {b: T.mean("covert-channel", b, "refill_heldout_acc") for b in SI}, B["occ"],
         [(T.pc_acc(T.CAN), G5, 0.45), (T.pc_acc(o3p), O3S, 0.12), (T.pc_acc(T.A76W), A76S, -0.2)], (40, 102), False,
         None, True),
        ("Flush+Reload (% bits correct)", {b: acc(fr, b) for b in SI}, B["fr"],
         [(acc(fr, T.CAN), G5, 0.45), (acc(fr, T.O3W), O3S, 0.12), (acc(fr, T.A76W), A76S, -0.2),
          (qbest("fr", lambda q: acc(fr, q)), QM, -0.45)], (40, 102), False, None, False),
        ("Evict+Reload (% bits correct)", {b: acc(er, b) for b in T.ER_BOARDS}, B["er"],
         [(acc(er, T.CAN), G5, 0.45), (acc(er, T.O3W), O3S, 0.12), (acc(er, T.A76W), A76S, -0.2),
          (qbest("er", lambda q: acc(er, q)), QM, -0.45)], (40, 102), False,
         {"blade3-a55": acc(er, "blade3-a55")}, False),
        ("Shared line (% bits correct)", {b: acc(sh, b) for b in SI}, B["sh"],
         [(acc(sh, T.CAN), G5, 0.45), (acc(sh, T.O3W), O3S, 0.12), (acc(sh, T.A76W), A76S, -0.2),
          (qbest("sh", lambda q: acc(sh, q)), QM, -0.45)], (40, 102), False, None, False),
        ("Arch. timing (ns/iter)", {b: nsi(b) for b in SI}, B["tt"],
         [(nsi(T.TT_SOURCE[T.CAN]), G5, 0.45), (nsi(o3t), O3S, 0.12), (nsi(T.A76W), A76S, -0.2),
          (qbest("tt", qns), QM, -0.45)],
         (0.8, 14), True, None, False),
    ]
    keys = ["occ", "fr", "er", "sh", "tt"]
    # verdict columns, each headed by the marker its rows use; None is the plotted QEMU setup
    heads = [(G5, T.CAN), (O3S, T.O3W), (A76S, T.A76W), (QM, None)]
    xcols = (1.05, 1.11, 1.17, 1.23)
    fig, axs = plt.subplots(len(rows), 1, figsize=(COL, 2.6), gridspec_kw={"hspace": 1.25, "right": 0.80})
    for ax, key, (label, si_vals, (lo, hi, _tol), marks, xlim, log, excl, no_counter) in zip(axs, keys, rows):
        _band_row(ax, si_vals, lo, hi, marks, xlim, log, excl)
        ax.set_title(label, loc="left", fontsize=6, pad=1.5)
        has_q = any(m[1] is QM for m in marks)
        for (_style, setup), xpos in zip(heads, xcols):
            if setup is not None:
                ok = T.measure(key, setup)[1]
            elif has_q and key in qsetup:
                ok = T.measure(key, qsetup[key])[1]
            else:
                ok = None
            if ok is None:
                ax.text(xpos, 0.5, "–$^c$" if (setup is None and no_counter) else "–", transform=ax.transAxes,
                        color=C_N, fontsize=6.5, va="center", ha="center")
            else:
                ax.text(xpos, 0.5, r"$\checkmark$" if ok else r"$\times$", transform=ax.transAxes,
                        color=C_G if ok else C_L, fontsize=9, va="center", ha="center")
        if label.endswith("(% bits correct)") and label != "Shared line (% bits correct)":
            ax.tick_params(axis="x", labelbottom=False)
        if log:
            ax.set_xticks([1, 2, 3, 5, 10])
            ax.set_xticklabels(["1", "2", "3", "5", "10"])
            ax.minorticks_off()
    handles = [plt.Line2D([], [], marker=BOARD_MK[b], color=C_SI, ls="none", ms=4.2, label=BOARD_LB[b]) for b in SI]
    handles += [plt.Line2D([], [], marker=BOARD_MK["blade3-a55"], mfc="white", mec=C_SI, ls="none", ms=4.2,
                           label="A55, gate fails"),
                plt.Rectangle((0, 0), 1, 1, label="silicon band", **BAND),
                plt.Line2D([], [], **G5, label="gem5 " + T.NAME[T.CAN]),
                plt.Line2D([], [], **O3S, label="gem5 " + T.NAME[T.O3W]),
                plt.Line2D([], [], **A76S, label="gem5 " + T.NAME[T.A76W]),
                plt.Line2D([], [], **QM, label="QEMU (setup nearest the band)")]
    fig.legend(handles=handles, loc="lower center", ncol=4, bbox_to_anchor=(0.5, -0.06),
               fontsize=4.8, handlelength=1.0, columnspacing=0.6, handletextpad=0.3,
               labelspacing=0.25, markerscale=0.7, borderpad=0.2)
    axs[0].text(sum(xcols) / len(xcols), 2.05, "agrees?", transform=axs[0].transAxes,
                fontsize=6, ha="center", va="bottom", fontweight="bold")
    for (style, _s), xpos in zip(heads, xcols):
        axs[0].plot([xpos], [1.62], transform=axs[0].transAxes, clip_on=False, **{**style, "ms": style["ms"] * 0.8})
    save(fig, "fig4_differences")


# ------------------------------------------------------------------ Fig. 5 ----
def _lolli(ax: plt.Axes, y: float, v: float, base: float, color: str) -> None:
    ax.hlines(y, base, v, color=color, lw=1.3, alpha=0.9)
    ax.plot([v], [y], "o", color=color, ms=4.8, mec="white", mew=0.5, zorder=3)


def _rowstyle(ax: plt.Axes) -> None:
    ax.grid(axis="y", visible=False)
    ax.grid(axis="x", linestyle=":", linewidth=0.5, alpha=0.7)
    ax.spines["left"].set_visible(False)
    ax.tick_params(axis="y", length=0)


def fig5() -> None:
    """Flush+Reload: the accuracy (growing leftward from the centre) next to the flush gate's miss/hit ratio."""
    fr = "flush-reload"
    a76 = [("gem5 " + T.NAME[st], st, "ok" if (T.mean(fr, st, "flush_works") or 0) >= 0.5 else "bad")
           for st in (T.A76W, T.A76D) if T.mean(fr, st, "time_heldout_acc") is not None]
    rows = [("RPi3", "rpi3-a53", "si"), ("i.MX", "imx8mm-a53", "si"), ("A55", "blade3-a55", "si"),
            ("A76", "blade3-a76", "si"), ("gem5 " + T.NAME[T.CAN], T.CAN, "ok"), ("gem5 " + T.NAME[T.STR], T.STR, "ok"),
            ("gem5 " + T.NAME[T.O3W], T.O3W, "ok"), ("gem5 " + T.NAME[T.LEG], T.LEG, "bad"),
            ("gem5 " + T.NAME[T.STK], T.STK, "bad"), ("gem5 " + T.NAME[T.O3], T.O3, "bad")]
    rows = [r for r in rows if r[2] != "bad"] + [r for r in a76 if r[2] != "bad"] \
        + [r for r in rows if r[2] == "bad"] + [r for r in a76 if r[2] == "bad"]
    fig = plt.figure(figsize=(3.45, 2.3 * len(rows) / 10))
    gs = fig.add_gridspec(1, 3, width_ratios=[1, 0.1, 1], wspace=0.0, left=0.02, right=0.98, top=0.88)
    col = {"si": C_SI, "ok": C_G, "bad": C_L}
    ys = np.arange(len(rows))[::-1]
    axA = fig.add_subplot(gs[0, 0])
    axM = fig.add_subplot(gs[0, 1], sharey=axA)
    axR = fig.add_subplot(gs[0, 2], sharey=axA)
    leg_y = None
    for y, (name, s, k) in zip(ys, rows):
        _lolli(axA, y, T.mean(fr, s, "time_heldout_acc"), 40, col[k])
        _lolli(axR, y, T.mean(fr, s, "t_miss") / T.mean(fr, s, "t_hit"), 0.8, col[k])
        if s == T.LEG:
            leg_y = y
    for ax in (axA, axM, axR):
        ax.axhspan(leg_y - 0.5, leg_y + 0.5, color=C_L, alpha=0.09, lw=0)
        _rowstyle(ax)
    axA.annotate("97 %", xy=(97, leg_y), xytext=(84, leg_y - 1.6), fontsize=5.5, color=C_L, ha="right",
                 arrowprops=dict(arrowstyle="-", color=C_L, lw=0.5))
    axR.annotate("1.00: no gap", xy=(1.0, leg_y), xytext=(3.4, leg_y - 1.35), fontsize=5.5, color=C_L,
                 ha="left", va="center", zorder=6,
                 bbox=dict(facecolor="white", edgecolor="none", pad=0.4, alpha=0.9),
                 arrowprops=dict(arrowstyle="-", color=C_L, lw=0.5))
    axA.axvline(50, color=C_N, ls="--", lw=0.6)
    axA.set_xlim(103, 40)
    axA.set_xticks([100, 75, 50])
    axA.set_yticks(ys)
    axA.tick_params(axis="y", labelleft=False, left=False)
    axA.spines["left"].set_visible(False)
    axA.set_ylim(-0.6, len(rows) - 0.05)
    # row labels centred on the junction of the two halves
    axM.set_xlim(0, 1)
    axM.axis("off")
    axM.set_zorder(5)
    for y, (name, _, k) in zip(ys, rows):
        bg = "#fcebeb" if y == leg_y else "white"
        axM.text(0.5, y + 0.2, name, fontsize=5, color=col[k], ha="center", va="bottom", clip_on=False,
                 bbox=dict(facecolor=bg, edgecolor="none", pad=0.4, alpha=0.9))
    axA.set_xlabel("bits decoded correctly (%)", fontsize=6)
    axA.set_title("what the accuracy says", fontsize=6, pad=3)
    axR.set_xscale("log")
    axR.set_xlim(0.8, 17)
    axR.set_xticks([1, 2, 5, 10])
    axR.set_xticklabels(["1", "2", "5", "10"])
    axR.minorticks_off()
    axR.axvline(1, color=C_N, ls="--", lw=0.6)
    axR.tick_params(axis="y", labelleft=False, left=False)
    axR.spines["left"].set_visible(False)
    axR.set_xlabel("miss / hit latency", fontsize=6)
    axR.set_title("what the flush gate measures", fontsize=6, pad=3)
    _fit_tight_width(fig, 3.45)
    save(fig, "fig5_flushreload")


ALL = {"fig3": fig3, "fig4": fig4, "fig5": fig5}

if __name__ == "__main__":
    for key in sys.argv[1:] or list(ALL):
        ALL[key]()
