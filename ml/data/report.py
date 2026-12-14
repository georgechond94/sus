"""`make data-report`: an HTML report on the processed dataset (spec "Checks").

    uv run python -m ml.data.report [--data data/processed] [--out data/report.html]

Self-contained HTML (inline SVG bars, no external assets).
"""

from __future__ import annotations

import argparse
import html
import json
import random
from collections import Counter
from collections.abc import Iterable, Sequence
from pathlib import Path
from typing import Any

import pyarrow.parquet as pq

from ml.core.codec import decode_chords
from ml.core.format import roman_numeral
from ml.core.key import Key, Mode

CSS = """
:root { --bg:#fbfaf7; --fg:#1d1c1a; --muted:#6b675f; --bar:#3d6ea8; --line:#e4e0d8; --warn:#b5482e; }
@media (prefers-color-scheme: dark) { :root { --bg:#16171a; --fg:#eceae4; --muted:#9a968d;
  --bar:#7aa7dc; --line:#2b2d31; --warn:#e07a5f; } }
body { background:var(--bg); color:var(--fg); font:15px/1.5 -apple-system, system-ui, sans-serif;
  max-width: 1080px; margin: 0 auto; padding: 24px 16px 64px; }
h1 { font-size: 26px; margin-bottom: 4px; } h2 { font-size: 19px; margin-top: 40px;
  border-top: 1px solid var(--line); padding-top: 20px; }
.muted { color: var(--muted); } .warn { color: var(--warn); font-weight: 600; }
table { border-collapse: collapse; width: 100%; font-variant-numeric: tabular-nums; }
td, th { padding: 4px 8px; border-bottom: 1px solid var(--line); text-align: left; vertical-align: top; }
th { color: var(--muted); font-weight: 500; } td.num { text-align: right; }
.bar { fill: var(--bar); } svg text { fill: var(--fg); font-size: 12px; }
.grid { display:grid; grid-template-columns: repeat(auto-fit, minmax(300px, 1fr)); gap: 24px; }
.kpi { font-size: 28px; font-weight: 650; } code { font-size: 13px; }
"""


def bars(items: Sequence[tuple[str, float]], width: int = 480, fmt: str = "{:,.0f}") -> str:
    if not items:
        return "<p class=muted>none</p>"
    row, label_w = 20, 150
    mx = max(v for _, v in items) or 1
    h = row * len(items) + 4
    out = [f'<svg viewBox="0 0 {width} {h}" width="100%" role="img">']
    for i, (label, v) in enumerate(items):
        y = i * row
        w = (width - label_w - 70) * v / mx
        out.append(f'<text x="0" y="{y + 14}">{html.escape(label[:22])}</text>')
        out.append(
            f'<rect class="bar" x="{label_w}" y="{y + 3}" width="{w:.1f}" height="14" rx="2"/>'
        )
        out.append(f'<text x="{label_w + w + 6:.1f}" y="{y + 14}">{fmt.format(v)}</text>')
    out.append("</svg>")
    return "".join(out)


def table(rows: Iterable[Sequence[Any]], header: Sequence[str]) -> str:
    head = "".join(f"<th>{html.escape(h)}</th>" for h in header)
    body = []
    for r in rows:
        cells = []
        for v in r:
            cls = ' class="num"' if isinstance(v, (int, float)) else ""
            text = (
                f"{v:,.4g}"
                if isinstance(v, float)
                else (f"{v:,}" if isinstance(v, int) else str(v))
            )
            cells.append(f"<td{cls}>{html.escape(text)}</td>")
        body.append("<tr>" + "".join(cells) + "</tr>")
    return f"<table><tr>{head}</tr>{''.join(body)}</table>"


def ngrams(sample: list[tuple[str, str]], n: int, top: int) -> list[tuple[str, int]]:
    c: Counter[str] = Counter()
    for chords_text, mode in sample:
        key = Key(0, Mode(mode))
        romans = [roman_numeral(ch, key) for ch in decode_chords(chords_text)]
        for i in range(len(romans) - n + 1):
            c[" – ".join(romans[i : i + n])] += 1
    return c.most_common(top)


def build(data: Path) -> str:
    summary = json.loads((data / "summary.json").read_text())
    key_eval_path = data.parent / "key_eval.json"
    key_eval = json.loads(key_eval_path.read_text()) if key_eval_path.exists() else None
    t = pq.read_table(
        data / "windows.parquet",
        columns=["source", "split", "style", "mode", "length", "complexity", "cplx", "hrhy",
                 "loop", "chords", "key_detected"],
    )  # fmt: skip
    cols = {name: t.column(name).to_pylist() for name in t.column_names}
    n = t.num_rows
    chords_by_source: Counter[str] = Counter()
    for src, ln in zip(cols["source"], cols["length"], strict=True):
        chords_by_source[src] += ln
    rng = random.Random(0)
    idx = rng.sample(range(n), min(n, 400_000))
    sample = [(cols["chords"][i], cols["mode"][i]) for i in idx]
    parts: list[str] = []
    parts.append("<h1>chordgen data report</h1>")
    parts.append(
        f"<p class=muted>{n:,} windows from {sum(summary['songs_kept'].values()):,} songs · "
        f"built in {summary['seconds']:,.0f} s · complexity edges "
        f"{[round(e, 3) for e in summary['complexity_edges']]}</p>"
    )
    split = Counter(cols["split"])
    parts.append('<div class="grid">')
    for name in ("train", "valid", "test"):
        parts.append(
            f'<div><div class="kpi">{split[name]:,}</div><div class=muted>{name} windows</div></div>'
        )
    if key_eval:
        parts.append(
            f'<div><div class="kpi">{key_eval["agreement_when_kept"]:.1%}</div><div class=muted>key '
            f"agreement on kept songs (all: {key_eval['agreement']:.1%})</div></div>"
        )
    parts.append("</div>")

    parts.append("<h2>Sources</h2>")
    rows = []
    for src in summary["songs_in"]:
        rows.append([
            src, summary["songs_in"].get(src, 0), summary["songs_kept"].get(src, 0),
            summary["windows_by_source"].get(src, 0), summary["duplicates_by_source"].get(src, 0),
            chords_by_source.get(src, 0),
            f"{summary['parse_failure_rate'].get(src, 0):.3%}",
        ])  # fmt: skip
    parts.append(table(rows, ["source", "songs in", "songs kept", "windows", "duplicates dropped",
                              "chords", "unparseable"]))  # fmt: skip
    bad = [s for s, r in summary["parse_failure_rate"].items() if r >= 0.005]
    parts.append(
        f"<p class=warn>Above the 0.5% target: {', '.join(bad)}</p>"
        if bad
        else "<p>Every source is under the 0.5% unparseable target.</p>"
    )
    drops = [[s, summary["dropped_unparseable"].get(s, 0), summary["dropped_key_confidence"].get(s, 0),
              summary["dropped_short"].get(s, 0)] for s in summary["songs_in"]]  # fmt: skip
    parts.append("<h3>Dropped songs</h3>")
    parts.append(table(drops, ["source", ">5% unparseable", "key confidence < 0.6", "too short"]))

    parts.append("<h2>Balance</h2><div class=grid>")
    for title, col in (("Style", "style"), ("Mode", "mode"), ("Harmonic rhythm", "hrhy"),
                       ("Complexity bucket", "cplx")):  # fmt: skip
        c = Counter(cols[col])
        items = sorted(c.items(), key=lambda kv: -kv[1] if col != "cplx" else kv[0])
        parts.append(f"<div><h3>{title}</h3>{bars([(str(k), float(v)) for k, v in items])}</div>")
    lengths = Counter(cols["length"])
    parts.append(
        f"<div><h3>Length (chords)</h3>{bars([(str(k), float(lengths[k])) for k in sorted(lengths)])}</div>"
    )
    loops = Counter(cols["loop"])
    parts.append(
        f"<div><h3>Loop flag</h3>{bars([('loops', float(loops[True])), ('no', float(loops[False]))])}</div>"
    )
    parts.append("</div>")

    parts.append("<h2>Complexity histogram</h2>")
    hist: Counter[float] = Counter(round(x * 4) / 4 for x in cols["complexity"])
    hist_items = [(f"{k:.2f}", float(hist[k])) for k in sorted(hist) if k <= 6]
    parts.append(bars(hist_items, width=900))

    parts.append("<h2>Top n-grams (Roman numerals, 400k-window sample)</h2><div class=grid>")
    for k, top in ((2, 40), (3, 30), (4, 30)):
        grams = ngrams(sample, k, top)
        parts.append(
            f"<div><h3>{k}-grams</h3>"
            + table([(g, c) for g, c in grams], ["n-gram", "count"])
            + "</div>"
        )
    parts.append("</div>")
    top100 = ngrams(sample, 4, 100)
    parts.append("<h3>Top 100 four-chord sequences</h3>")
    parts.append(
        table([(i + 1, g, c) for i, (g, c) in enumerate(top100)], ["#", "sequence", "count"])
    )

    parts.append("<h2>Key detection</h2>")
    conf = summary["key_confidence_hist"]
    parts.append(
        "<p>Confidence of detected keys (songs without an annotated key); below 0.6 is dropped.</p>"
    )
    parts.append(
        bars(
            [(f"{i / 20:.2f}–{(i + 1) / 20:.2f}", float(v)) for i, v in enumerate(conf)], width=700
        )
    )
    if key_eval:
        parts.append(table(
            [[k, v if not isinstance(v, float) else round(v, 4)] for k, v in key_eval.items()
             if k not in ("model", "per_source")], ["metric", "value"]))  # fmt: skip
        parts.append("<h3>Agreement with annotated keys by source (held-out half)</h3>")
        parts.append(
            bars(sorted(key_eval["per_source"].items(), key=lambda kv: -kv[1]), fmt="{:.1%}")
        )
    det = Counter(cols["key_detected"])
    parts.append(
        f"<p class=muted>{det[True]:,} windows use a detected key; {det[False]:,} an annotated one. "
        f"Detected modes: {summary['detected_modes']}</p>"
    )

    parts.append("<h2>Top parse failures</h2>")
    for src, fails in summary["top_parse_failures"].items():
        if fails:
            parts.append(
                f"<h3>{html.escape(src)}</h3>"
                + table([(s, c) for s, c in fails[:15]], ["symbol", "count"])
            )
    body = "\n".join(parts)
    return (
        f"<!doctype html><html lang=en><head><meta charset=utf-8><meta name=viewport "
        f"content='width=device-width, initial-scale=1'><title>chordgen data report</title>"
        f"<style>{CSS}</style></head><body>{body}</body></html>"
    )


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--data", type=Path, default=Path("data/processed"))
    ap.add_argument("--out", type=Path, default=Path("data/report.html"))
    args = ap.parse_args(argv)
    args.out.write_text(build(args.data), encoding="utf-8")
    print(f"wrote {args.out}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
