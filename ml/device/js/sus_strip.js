// chordgen card strip (jsui, ADR 0025): 16 chord cards in two rows and the alternatives dots.
// In:  strip <progression|anykey|follow>, cell <i> <primary> <secondary> <locked>,
//      lit <i> <0|1>, alts <count> <showing>
// Out: audition <i> <1|0> (press / release), lock <i> <0|1>, option <i>
// Max's js is ES5: no let/const, arrows or template strings.
mgraphics.init();
mgraphics.relative_coords = 0;
mgraphics.autofill = 0;
inlets = 1;
outlets = 1;

var W = 470, H = 100, TOP = 13, GAP = 3, CARD_H = 42, LOCK = 12;
var CARD_W = (W - 7 * GAP) / 8;
var mode = "progression";
var cells = [];
for (var c = 0; c < 16; c++) cells.push({ primary: "", secondary: "", locked: 0, lit: 0 });
var nalts = 0, showing = 0;
var pressed = -1;

var COL = {
  bg: [0.149, 0.149, 0.149, 1],
  card: [0.2, 0.2, 0.2, 1],
  empty: [0.17, 0.17, 0.17, 1],
  play: [0.26, 0.42, 0.55, 1],
  lock: [1.0, 0.86, 0.5, 1],
  text: [0.94, 0.94, 0.94, 1],
  sub: [0.62, 0.71, 0.78, 1],
  dim: [0.55, 0.55, 0.55, 1],
  dot: [0.33, 0.33, 0.33, 1],
  dotOn: [0.85, 0.65, 0.29, 1],
};

function rgba(g, c) {
  g.set_source_rgba(c[0], c[1], c[2], c[3]);
}

function cardRect(i) {
  var row = Math.floor(i / 8), col = i % 8;
  return [col * (CARD_W + GAP), TOP + row * (CARD_H + GAP), CARD_W, CARD_H];
}

function dotCenter(i) {
  return [70 + i * 11, 6];
}

// What a click at (x, y) hits: {kind: "card" | "lock" | "dot", index} or null.
function hit(x, y) {
  for (var d = 0; d < nalts; d++) {
    var p = dotCenter(d);
    if (Math.abs(x - p[0]) <= 5 && Math.abs(y - p[1]) <= 6) return { kind: "dot", index: d };
  }
  for (var i = 0; i < 16; i++) {
    var r = cardRect(i);
    if (x < r[0] || x >= r[0] + r[2] || y < r[1] || y >= r[1] + r[3]) continue;
    if (cells[i].primary === "") return null;
    var corner = x >= r[0] + r[2] - LOCK && y >= r[1] + r[3] - LOCK;
    if (corner && mode === "progression") return { kind: "lock", index: i };
    return { kind: "card", index: i };
  }
  return null;
}

function heading() {
  if (mode === "anykey") return "the chord on each root";
  if (mode === "follow") return "heard  ·  next (footswitch: the first)";
  return nalts > 1 ? "alternatives" : "";
}

function strip(m) {
  mode = String(m);
  mgraphics.redraw();
}

function cell(i, primary, secondary, locked) {
  if (i < 0 || i >= 16) return;
  cells[i].primary = primary === undefined ? "" : String(primary);
  cells[i].secondary = secondary === undefined ? "" : String(secondary);
  cells[i].locked = locked ? 1 : 0;
  mgraphics.redraw();
}

function lit(i, on) {
  if (i < 0 || i >= 16) return;
  cells[i].lit = on ? 1 : 0;
  mgraphics.redraw();
}

function alts(count, show) {
  nalts = Math.max(0, Math.min(4, count));
  showing = show;
  mgraphics.redraw();
}

function fitText(g, s, size, maxw) {
  while (size > 7) {
    g.set_font_size(size);
    if (g.text_measure(s)[0] <= maxw) break;
    size -= 1;
  }
  return size;
}

function paint() {
  var g = mgraphics;
  rgba(g, COL.bg);
  g.rectangle(0, 0, W, H);
  g.fill();
  g.select_font_face("Arial");
  g.set_font_size(9);
  rgba(g, COL.dim);
  g.move_to(0, 9);
  g.show_text(heading());
  if (mode === "progression") {
    for (var d = 0; d < nalts; d++) {
      var p = dotCenter(d);
      rgba(g, d === showing ? COL.dotOn : COL.dot);
      g.ellipse(p[0] - 3, p[1] - 3, 6, 6);
      g.fill();
    }
  }
  for (var i = 0; i < 16; i++) {
    var r = cardRect(i), cl = cells[i];
    var blank = cl.primary === "";
    rgba(g, blank ? COL.empty : cl.lit ? COL.play : COL.card);
    g.rectangle_rounded(r[0], r[1], r[2], r[3], 4, 4);
    g.fill();
    if (cl.locked) {
      rgba(g, COL.lock);
      g.set_line_width(1.5);
      g.rectangle_rounded(r[0] + 0.75, r[1] + 0.75, r[2] - 1.5, r[3] - 1.5, 4, 4);
      g.stroke();
    }
    if (blank) continue;
    g.select_font_face("Arial Bold");
    fitText(g, cl.primary, 11, r[2] - 6);
    rgba(g, COL.text);
    g.move_to(r[0] + 4, r[1] + 14);
    g.show_text(cl.primary);
    g.select_font_face("Arial");
    fitText(g, cl.secondary, 9, r[2] - 6 - (mode === "progression" ? LOCK : 0));
    rgba(g, COL.sub);
    g.move_to(r[0] + 4, r[1] + 28);
    g.show_text(cl.secondary);
    if (mode === "progression") {  // the lock: a small padlock in the corner
      var lx = r[0] + r[2] - 10, ly = r[1] + r[3] - 9;
      rgba(g, cl.locked ? COL.lock : COL.dim);
      g.rectangle(lx, ly + 3, 6, 5);
      g.fill();
      g.set_line_width(1);
      g.arc(lx + 3, ly + 3, 2, Math.PI, 2 * Math.PI);
      g.stroke();
    }
  }
}

function onclick(x, y) {
  var h = hit(x, y);
  if (!h) return;
  if (h.kind === "dot") {
    outlet(0, "option", h.index);
  } else if (h.kind === "lock") {
    outlet(0, "lock", h.index, cells[h.index].locked ? 0 : 1);
  } else {
    pressed = h.index;
    outlet(0, "audition", h.index, 1);
  }
}
onclick.local = 1;

function ondrag(x, y, button) {
  if (button === 0 && pressed >= 0) {  // released
    outlet(0, "audition", pressed, 0);
    pressed = -1;
  }
}
ondrag.local = 1;
