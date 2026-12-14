// sus clip writer (js, ADR 0025): writes the progression into Live through the Live API.
// In:  clip begin <beats> <name>, clip note <pitch> <start> <dur> <vel>, clip end.
// Out: notice <text> (for the status line).
// Where it goes follows the view in front:
// - Arrangement: on the selected MIDI track, at the bar of the playhead (Live 12.1+).
// - Session: into the selected clip slot, or the first empty slot below it on that track.
// An existing clip is never overwritten. The new clip is shown in the clip view.
// Max's js is ES5: no let/const, arrows or template strings.
inlets = 1;
outlets = 1;

var pending = null;

function notice(text) {
  outlet(0, "notice", text);
}

function clip() {
  var a = arrayfromargs(arguments);
  var what = a[0];
  if (what === "begin") {
    pending = { length: Number(a[1]), name: a.slice(2).join(" "), notes: [] };
  } else if (what === "note" && pending) {
    pending.notes.push({
      pitch: Number(a[1]),
      start_time: Number(a[2]),
      duration: Number(a[3]),
      velocity: Number(a[4]),
      mute: 0,
    });
  } else if (what === "end" && pending) {
    var job = pending;
    pending = null;
    notice(write(job));
  }
}

// The ids in a Live API list value: ["id", 3, "id", 7] -> [3, 7].
function ids(value) {
  var out = [];
  for (var i = 0; i + 1 < value.length; i += 2) if (value[i] === "id") out.push(Number(value[i + 1]));
  return out;
}

function valid(api) {
  return api && Number(api.id) !== 0;
}

function first(api, prop) {
  var v = api.get(prop);
  return v && v.length !== undefined ? v[0] : v;
}

// Fills a new, empty clip with the job's notes and names it.
function fill(clipApi, job) {
  clipApi.set("name", job.name);
  clipApi.call("add_new_notes", { notes: job.notes });
}

// Shows the new clip in the clip view.
function reveal(clipApi) {
  var view = new LiveAPI("live_set view");
  if (valid(view)) view.set("detail_clip", "id", Number(clipApi.id));
}

// A note when the clip landed on sus's own track: its notes would play sus's keys.
function ownTrackNote(trackId) {
  var me = new LiveAPI("this_device canonical_parent");
  if (valid(me) && Number(me.id) === Number(trackId))
    return " (on this device's own track, its notes will play sus: move it to an instrument track)";
  return "";
}

function writeArrangement(job) {
  var track = new LiveAPI("live_set view selected_track");
  if (!valid(track) || Number(first(track, "has_midi_input")) !== 1)
    return "select a MIDI track to write the progression to";
  var song = new LiveAPI("live_set");
  var num = Number(first(song, "signature_numerator")) || 4;
  var den = Number(first(song, "signature_denominator")) || 4;
  var bar = (num * 4) / den;
  var at = Math.floor(Number(first(song, "current_song_time")) / bar + 1e-9) * bar;
  var before = ids(track.get("arrangement_clips"));
  track.call("create_midi_clip", at, job.length);
  var after = ids(track.get("arrangement_clips"));
  var made = null;
  for (var i = 0; i < after.length; i++) {
    if (before.indexOf(after[i]) >= 0) continue;
    made = new LiveAPI("id " + after[i]);
    break;
  }
  if (!valid(made))
    return "Live could not add the clip here (Arrangement needs Live 12.1+): try Session view";
  fill(made, job);
  reveal(made);
  return (
    "wrote " + job.name + " at bar " + (Math.round(at / bar) + 1) +
    " of the selected track" + ownTrackNote(track.id)
  );
}

function writeSession(job) {
  var slot = new LiveAPI("live_set view highlighted_clip_slot");
  if (!valid(slot)) return "select a clip slot on a MIDI track to write the progression to";
  var trackId = ids(slot.get("canonical_parent"))[0];
  var track = new LiveAPI("id " + trackId);
  if (!valid(track) || Number(first(track, "has_midi_input")) !== 1)
    return "select a clip slot on a MIDI track to write the progression to";
  var slots = ids(track.get("clip_slots"));
  var row = slots.indexOf(Number(slot.id));
  var target = null;
  for (var i = Math.max(row, 0); i < slots.length; i++) {  // the slot, or the first empty below
    var s = i === row ? slot : new LiveAPI("id " + slots[i]);
    if (Number(first(s, "has_clip")) !== 1) {
      target = s;
      row = i;
      break;
    }
  }
  if (!target) return "no empty clip slot at or below the selected one on this track";
  target.call("create_clip", job.length);
  var made = new LiveAPI("id " + ids(target.get("clip"))[0]);
  if (!valid(made)) return "Live did not create the clip";
  fill(made, job);
  reveal(made);
  return "wrote " + job.name + " to scene " + (row + 1) + " of that track" + ownTrackNote(trackId);
}

// Writes `job` ({length, name, notes}) where the view in front says; returns the notice.
function write(job) {
  var app = new LiveAPI("live_app view");
  var view = valid(app) ? String(first(app, "focused_document_view")) : "Session";
  return view === "Arranger" ? writeArrangement(job) : writeSession(job);
}
