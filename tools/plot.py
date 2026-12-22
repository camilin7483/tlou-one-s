"""Build the README plot from the public, numeric-only sample table."""
import csv
from pathlib import Path

docs = Path(__file__).resolve().parents[1] / "docs"
with (docs / "run-81.csv").open(encoding="utf-8") as source:
    rows = [list(map(int, row)) for row in list(csv.reader(source))[1:]]
assert len(rows) == 71 and rows[-1] == [713469, 20152, 4300, 4418, 0, 0]
assert all(a[0] < b[0] and a[1] <= b[1] for a, b in zip(rows, rows[1:]))
assert all(0 <= r[2] <= r[3] <= 4418 and not any(r[4:]) for r in rows)

svg = ['<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 960 365" width="960" height="365">',
       '<title>Build .81 loading sequence, Xbox One S</title>',
       '<rect width="960" height="365" rx="14" fill="#101922"/>',
       '<g font-family="DejaVu Sans, sans-serif" font-size="16" fill="#d1dce5">']


def label(x, y, value, size=16, color="#d1dce5"):
    svg.append(f'<text x="{x}" y="{y}" font-size="{size}" fill="{color}">{value}</text>')


label(38, 42, "Xbox One S   /   Build .81", 24, "#ffffff")
label(606, 41, "LOADING SEQUENCE    •    71 SAMPLES", 15)
for top, col, scale, title, color in [
        (92, 2, 5120, "UWP memory   /   4,418 MiB peak of 5,120 MiB", "#67dfc4"),
        (221, 1, 21000, "Cumulative presentations   /   20,152 at the final sample", "#ffc779")]:
    label(40, top - 12, title, 17, color)
    for y in (top, top + 83):
        svg.append(f'<path d="M40 {y}H920" stroke="#384955"/>')
    pts = " ".join(f"{40+r[0]/720000*880:.1f},{top+83-r[col]*83/scale:.1f}" for r in rows)
    svg.append(f'<polyline points="{pts}" fill="none" stroke="{color}" stroke-width="3"/>')
for i in range(7):
    label(36 + 145 * i, 336, str(i * 2) + (" min" if i == 6 else ""))
svg.append("</g></svg>")
(docs / "loading.svg").write_text("\n".join(svg) + "\n", encoding="utf-8")
