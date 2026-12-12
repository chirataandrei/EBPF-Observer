#!/bin/bash
# Builds REPORT.pdf from REPORT.md (pandoc -> HTML -> weasyprint), with the
# pictures from plots/ embedded.
#
# Usage: scripts/report-pdf.sh [OUTPUT.pdf]
# Needs: pandoc, weasyprint (apt install pandoc weasyprint fonts-dejavu-core)

set -euo pipefail

root=$(cd "$(dirname "$0")/.." && pwd)
cd "$root"
out=${1:-REPORT.pdf}
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

cat >"$tmp/report.css" <<'CSS'
@page {
	size: A4;
	margin: 20mm 16mm 18mm 16mm;
	@top-left {
		content: string(section);
		font: 7.5pt "DejaVu Sans", sans-serif;
		color: #666;
	}
	@top-right {
		content: "eBPF Market Data Observer";
		font: 7.5pt "DejaVu Sans", sans-serif;
		color: #666;
	}
	@bottom-center {
		content: counter(page);
		font: 8pt "DejaVu Sans", sans-serif;
		color: #666;
	}
}
@page :first {
	margin: 0;
	@top-left { content: none; }
	@top-right { content: none; }
	@bottom-center { content: none; }
}
html { font: 9.5pt/1.5 "DejaVu Sans", sans-serif; color: #191919; }
body { margin: 0; max-width: none; padding: 0; }
header#title-block-header { display: none; }

.cover { height: 297mm; break-after: page; position: relative; }
.cover .band { background: #0e3d7e; color: white; padding: 74mm 22mm 16mm; }
.cover .kind {
	font-size: 10pt;
	letter-spacing: 0.6mm;
	text-transform: uppercase;
	color: #84b9f3;
}
.cover .title { font-size: 30pt; font-weight: bold; margin: 5mm 0 4mm; }
.cover .sub { font-size: 12.5pt; line-height: 1.45; color: #dbe9fb; }
.cover .authors { font-size: 12pt; font-weight: bold; margin-top: 12mm; }
.cover .body { padding: 14mm 22mm 0; }
.cover .body p { font-size: 10.5pt; margin: 0 0 3mm; }
.cover table { margin-top: 8mm; font-size: 10pt; }
.cover td { padding: 3mm 0; background: none; border-bottom: 0.6pt solid #c2c2c2; }
.cover tr:first-child td { border-top: 0.6pt solid #c2c2c2; }
.cover td:first-child { width: 44mm; font-weight: bold; color: #1757ac; }
.cover .foot {
	position: absolute;
	bottom: 16mm;
	left: 22mm;
	font-size: 9pt;
	color: #666;
}

h1 { font-size: 19pt; margin: 0 0 5mm; color: #0e3d7e; }
h2 {
	font-size: 15pt;
	color: #0e3d7e;
	margin: 0 0 4mm;
	padding-bottom: 1.5mm;
	border-bottom: 1.2pt solid #257de0;
	break-before: page;
	string-set: section content();
}
h2#cuprins { break-before: auto; margin-top: 8mm; }
h3 { font-size: 11.5pt; margin: 7mm 0 2mm; color: #1757ac; }
h1, h2, h3 { break-after: avoid; }
p { margin: 0 0 2.6mm; }
p, li { orphans: 3; widows: 3; }
ul, ol { padding-left: 5mm; margin: 0 0 3mm; }
li { margin: 1mm 0; }
a { color: #1757ac; text-decoration: none; }
code { font: 8pt "DejaVu Sans Mono", monospace; }
p code, li code, td code, th code {
	background: #f1f3f6;
	padding: 0 0.6mm;
	border-radius: 0.6mm;
}
pre {
	background: #f7f8fa;
	border: 0.4pt solid #dfe3e8;
	border-left: 2pt solid #84b9f3;
	border-radius: 1mm;
	padding: 2mm 2.5mm;
	margin: 0 0 3mm;
	white-space: pre-wrap;
	overflow-wrap: anywhere;
}
pre code { font-size: 7.2pt; line-height: 1.4; }
table {
	border-collapse: collapse;
	width: 100%;
	margin: 1mm 0 4mm;
	font-size: 8pt;
	line-height: 1.35;
}
tr { break-inside: avoid; }
thead { display: table-header-group; }
th, td {
	border-bottom: 0.4pt solid #d9dde3;
	padding: 1.2mm 1.6mm;
	vertical-align: top;
	overflow-wrap: break-word;
}
th {
	background: #eaf2fc;
	border-bottom: 0.8pt solid #257de0;
	text-align: left;
	color: #0e3d7e;
}
tbody tr:nth-child(even) td { background: #fafbfc; }
td code, th code { font-size: 7.2pt; background: none; padding: 0; }
table.wide { font-size: 6.8pt; }
table.wide th, table.wide td { padding: 1mm 1mm; }
table.wide td code, table.wide th code { font-size: 6.4pt; }
img { max-width: 100%; max-height: 225mm; display: block; margin: 2mm auto 3mm; }
CSS

cat >"$tmp/cover.html" <<'COVER'
<div class="cover">
<div class="band">
<div class="kind">Raport de proiect</div>
<div class="title">eBPF Market Data Observer</div>
<div class="sub">Un proces văzut din kernel, o linie JSON pe secundă,<br>
și trei mecanisme IPC comparate cu ea: memorie partajată,<br>
socket UNIX și socket TCP.</div>
<div class="authors">Chirata Andrei · Nicolescu David</div>
</div>
<div class="body">
<table>
<tr><td>Secțiunile 1–3</td><td>cum au fost obținute datele și analiza cerută</td></tr>
<tr><td>Secțiunile 4–9</td><td>funcționalitățile observer-ului: ce fac, cum au fost verificate, ce arată</td></tr>
<tr><td>Secțiunile 10–11</td><td>limitele cunoscute și cum se reproduce</td></tr>
<tr><td>Secțiunea 12</td><td>cum am lucrat și cum am folosit un LLM</td></tr>
</table>
</div>
<div class="foot">Generat din REPORT.md cu scripts/report-pdf.sh</div>
</div>
COVER

pandoc -f gfm -t html5 --standalone --metadata title="eBPF Market Data Observer" \
	--metadata lang=ro -c "$tmp/report.css" -B "$tmp/cover.html" \
	-o "$tmp/report.html" REPORT.md

# Tables with many columns get a smaller font, so no word is split.
python3 - "$tmp/report.html" <<'PY'
import re
import sys

path = sys.argv[1]
html = open(path, encoding="utf-8").read()


def mark(m):
    head = m.group(0)
    cols = len(re.findall(r"<th\b", head))
    return head.replace("<table", '<table class="wide"', 1) if cols >= 8 else head


html = re.sub(r"<table>.*?</thead>", mark, html, flags=re.S)
open(path, "w", encoding="utf-8").write(html)
PY

weasyprint --base-url "$root/" "$tmp/report.html" "$out" 2>&1 |
	grep -v "Ignored .* unknown property" >&2 || true
echo "$out"
