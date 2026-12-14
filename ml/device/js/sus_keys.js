// chordgen keyboard view (jsui, ADR 0025): the notes sounding and the key zones, C1 to B5.
// In: kb <pitch> <velocity> (0 = off), zones <0|1>, clear
// Max's js is ES5.
mgraphics.init();
mgraphics.relative_coords = 0;
mgraphics.autofill = 0;
inlets = 1;
outlets = 0;

var W = 470, H = 30, LOW = 36, HIGH = 95;
var BLACK = [false, true, false, true, false, false, true, false, true, false, true, false];
var on = [];
for (var p = 0; p < 128; p++) on.push(0);
var showZones = 1;

function whiteCount() {
  var n = 0;
  for (var p = LOW; p <= HIGH; p++) if (!BLACK[p % 12]) n++;
  return n;
}

// The rectangle of key `pitch`: [x, y, w, h, black].
function keyRect(pitch) {
  var ww = W / whiteCount(), whites = 0;
  for (var p = LOW; p < pitch; p++) if (!BLACK[p % 12]) whites++;
  if (BLACK[pitch % 12]) return [whites * ww - ww * 0.3, 0, ww * 0.6, H * 0.6, true];
  return [whites * ww, 0, ww, H, false];
}

// The zone of a key with zones on: "switch" (C1-B1), "bass" (C2-B2), else "chord".
function zone(pitch) {
  if (!showZones) return "chord";
  if (pitch >= 36 && pitch < 48) return "switch";
  if (pitch >= 48 && pitch < 60) return "bass";
  return "chord";
}

function kb(pitch, velocity) {
  if (pitch < 0 || pitch > 127) return;
  on[pitch] = velocity > 0 ? 1 : 0;
  mgraphics.redraw();
}

function zones(v) {
  showZones = v ? 1 : 0;
  mgraphics.redraw();
}

function clear() {
  for (var p = 0; p < 128; p++) on[p] = 0;
  mgraphics.redraw();
}

function colour(pitch) {
  if (on[pitch]) return BLACK[pitch % 12] ? [0.25, 0.47, 0.66, 1] : [0.44, 0.63, 0.78, 1];
  if (BLACK[pitch % 12]) return [0.1, 0.1, 0.1, 1];
  var z = zone(pitch);
  if (z === "switch") return [0.72, 0.79, 0.84, 1];
  if (z === "bass") return [0.8, 0.75, 0.62, 1];
  return [0.85, 0.85, 0.85, 1];
}

function paint() {
  var g = mgraphics;
  g.set_source_rgba(0.149, 0.149, 0.149, 1);
  g.rectangle(0, 0, W, H);
  g.fill();
  var pass, p, r;
  for (pass = 0; pass < 2; pass++) {  // white keys, then black keys over them
    for (p = LOW; p <= HIGH; p++) {
      if (BLACK[p % 12] !== (pass === 1)) continue;
      r = keyRect(p);
      var c = colour(p);
      g.set_source_rgba(c[0], c[1], c[2], c[3]);
      g.rectangle(r[0] + (r[4] ? 0 : 0.5), r[1], r[2] - (r[4] ? 0 : 1), r[3]);
      g.fill();
    }
  }
}
