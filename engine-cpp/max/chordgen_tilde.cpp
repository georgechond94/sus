// sus~: the Max for Live wrapper around chordgen::device::DeviceCore (ADR 0016).
//
//   [sus~]  ->  left outlet: MIDI bytes for [midiout]; right outlet: status for the UI
//
// Messages: init (generate if empty), generate, reroll, note <pitch> <velocity> (slot keys), param
// <id> <value>, lock <i> <0|1>, bass <i> <-1..3>, shift <i> <n>, length <i> <sixteenths>, dump,
// restore <base64 state>. Out (right): chords/locks/lengths/fallback/model for the UI, and "state
// <base64>" whenever the progression or an edit changes, for the device's blob pattr (saved with
// the Live set). The model and tables come from a "sus-data" folder next to the external
// (sus~.mxo on macOS, sus~.mxe64 on Windows: a packaged device), else the user folder
// (~/Library/Application Support/sus or %APPDATA%\sus: a developer install); the user's ratings
// and favourites always live in the latter (device/paths.hpp, ADR 0030, 0033).

// Max's API registers methods by casting them to its generic `method` type. Newer clangs flag
// every such cast, and a later -Wextra on the command line would undo a -Wno- flag, so the
// warnings are switched off here, for this file only.
#if defined(__clang__)
#pragma clang diagnostic ignored "-Wunknown-warning-option"
#pragma clang diagnostic ignored "-Wcast-function-type"
#pragma clang diagnostic ignored "-Wcast-function-type-strict"
#pragma clang diagnostic ignored "-Wcast-function-type-mismatch"
#endif

#if defined(_WIN32)
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <dlfcn.h>
#endif

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <memory>
#include <stdexcept>
#include <string>

#include "device/base64.hpp"
#include "device/core.hpp"
#include "device/host_clock.hpp"
#include "device/params.hpp"
#include "device/paths.hpp"
#include "device/spsc.hpp"

extern "C" {
#include "ext.h"
#include "ext_itm.h"
#include "ext_obex.h"
#include "z_dsp.h"
}

namespace dev = chordgen::device;
namespace rh = chordgen::rhythm;

namespace {

struct MidiMsg {
  std::uint8_t b0, b1, b2;
};
using Ring = dev::Spsc<MidiMsg, 8192>;  // perform routine -> scheduler clock

}  // namespace

struct t_chordgen {
  t_pxobject ob;
  dev::DeviceCore* core;
  void* midi_out;
  void* info_out;
  void* clock;
  void* qelem;
  t_itm* itm;
  void* ui_clock;  // low-priority poll: refresh the UI after the worker publishes
  double sr;
  dev::HostClock* host;
  std::atomic<std::uint64_t>* blocks;  // perform calls (probe)
  std::atomic<double>* last_ppq;       // block start seen by the player (probe)
  std::atomic<int>* last_playing;
  std::uint64_t shown_serial;
  std::uint64_t shown_version;  // the strip as last drawn (chords, locks, alternative)
  int shown_tonic;
  std::array<float, dev::kNumParams> shown_params;  // as Live last knew them
  bool edited;                                      // an edit not yet sent out as state
  long polls;
  Ring* ring;
  std::array<rh::Event, 4096>* events;
  // UI v1 (ADR 0025): Roman numerals first on the cards; the cell lit; notes sounding (per
  // pitch, all channels) for the keyboard view.
  bool roman_first;
  int shown_lit;
  std::array<int, 128>* sounding;
  std::vector<std::string>* shown_favs;  // the favourites menu as last sent
  // Live's tempo from the Live API ("tempo <bpm>", live.observer on live_set). Max's own
  // transport (ITM) can report 120 while Live runs at another tempo, so this wins once known.
  std::atomic<double>* live_tempo;
};

// The tempo the device plays at: Live's (via the Live API) once known, else the ITM's.
static double host_tempo(const t_chordgen* x) {
  const double live = x->live_tempo->load(std::memory_order_relaxed);
  if (live > 0) return live;
  return x->itm ? itm_gettempo(x->itm) : 120.0;
}

static t_class* s_class = nullptr;

// This external's own binary (.../sus~.mxo/Contents/MacOS/sus~ or .../sus~.mxe64), to find
// the data packaged beside it (ADR 0030).
static std::filesystem::path module_path() {
#if defined(_WIN32)
  HMODULE self = nullptr;
  if (!GetModuleHandleExW(
          GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
          reinterpret_cast<LPCWSTR>(&module_path), &self))
    return {};
  std::wstring buf(MAX_PATH, L'\0');
  for (;;) {
    const DWORD n = GetModuleFileNameW(self, buf.data(), static_cast<DWORD>(buf.size()));
    if (n == 0) return {};
    if (n < buf.size()) return std::filesystem::path(buf.substr(0, n));
    buf.resize(buf.size() * 2);  // a long path: try again with room
  }
#else
  Dl_info info{};
  if (dladdr(reinterpret_cast<const void*>(&module_path), &info) == 0 || !info.dli_fname) return {};
  return info.dli_fname;
#endif
}

// Paths to and from the UTF-8 that Max's console and our chord names use. On Windows a plain
// std::string path is read in the ANSI code page, which garbles names like "Cø7".
static std::string utf8(const std::filesystem::path& p) {
  const auto u = p.u8string();
  return {u.begin(), u.end()};
}

static std::filesystem::path from_utf8(const std::string& s) {
  return std::filesystem::path(std::u8string(s.begin(), s.end()));
}

// ---- Audio ----------------------------------------------------------------------------------

static void cg_perform64(t_chordgen* x, t_object*, double**, long, double**, long,
                         long sampleframes, long, void*) {
  if (!x->core || !x->itm) return;
  const double res = itm_getresolution();
  const double tempo = host_tempo(x);
  const bool playing = itm_getstate(x->itm) != 0;
  const double at = itm_getticks(x->itm) / (res > 0 ? res : 480.0);
  const double len = static_cast<double>(sampleframes) / x->sr * tempo / 60.0;
  const dev::Transport t = x->host->next(at, len, playing, tempo);
  x->blocks->fetch_add(1, std::memory_order_relaxed);
  x->last_ppq->store(t.begin, std::memory_order_relaxed);
  x->last_playing->store(playing ? 1 : 0, std::memory_order_relaxed);
  const int n = x->core->process(t, *x->events);
  for (int i = 0; i < n; ++i) {
    const rh::Event& e = (*x->events)[static_cast<std::size_t>(i)];
    const std::uint8_t ch = e.channel & 0x0F;
    const std::uint8_t status = e.type == rh::EventType::NoteOn    ? 0x90
                                : e.type == rh::EventType::NoteOff ? 0x80
                                                                   : 0xB0;
    x->ring->push({static_cast<std::uint8_t>(status | ch), e.data1, e.data2});
  }
  if (n > 0) clock_delay(x->clock, 0);
}

static void cg_dsp64(t_chordgen* x, t_object* dsp64, short*, double samplerate, long, long) {
  x->sr = samplerate > 0 ? samplerate : 44100.0;
  object_method(dsp64, gensym("dsp_add64"), x, cg_perform64, 0, nullptr);
}

// Scheduler: send queued MIDI; ask the main thread to refresh the UI when a new progression
// was published.
static void cg_drain(t_chordgen* x) {
  MidiMsg m{};
  while (x->ring->pop(m)) {
    outlet_int(x->midi_out, m.b0);
    outlet_int(x->midi_out, m.b1);
    outlet_int(x->midi_out, m.b2);
    // The keyboard view: "kb <pitch> <velocity>" when a pitch starts or stops sounding.
    const int type = m.b0 & 0xF0;
    if (type != 0x90 && type != 0x80) continue;
    int& count = (*x->sounding)[m.b1 & 127];
    const int before = count;
    count = type == 0x90 && m.b2 > 0 ? count + 1 : std::max(0, count - 1);
    if ((before > 0) == (count > 0)) continue;
    t_atom a[2];
    atom_setlong(&a[0], m.b1);
    atom_setlong(&a[1], count > 0 ? std::max<int>(m.b2, 1) : 0);
    outlet_anything(x->info_out, gensym("kb"), 2, a);
  }
}

// ---- Main thread ----------------------------------------------------------------------------

static void cg_dump(t_chordgen* x) {
  if (!x->core) return;
  const auto snap = x->core->snapshot();
  x->shown_serial = snap.serial;
  x->shown_version = snap.version;
  x->shown_tonic = snap.sounding_tonic;
  std::vector<t_atom> av(snap.chords.size());
  for (std::size_t i = 0; i < snap.chords.size(); ++i)
    atom_setsym(&av[i], gensym(snap.chords[i].symbol.c_str()));
  outlet_anything(x->info_out, gensym("chords"), static_cast<short>(av.size()), av.data());
  std::vector<t_atom> lk(snap.chords.size());
  for (std::size_t i = 0; i < snap.chords.size(); ++i)
    atom_setlong(&lk[i], snap.chords[i].locked ? 1 : 0);
  outlet_anything(x->info_out, gensym("locks"), static_cast<short>(lk.size()), lk.data());
  std::vector<t_atom> du(snap.chords.size());
  for (std::size_t i = 0; i < snap.chords.size(); ++i)
    atom_setlong(&du[i], snap.chords[i].chord.duration().value_or(0));
  outlet_anything(x->info_out, gensym("lengths"), static_cast<short>(du.size()), du.data());
  // The card strip (ADR 0025): "strip <progression|anykey|follow>", then one message per card
  // (16): "cell <i> <primary> <secondary> <locked>"; an empty card has an empty primary.
  // Progression modes show the progression; any-key the chord on each root (C..B above the
  // key); follow the chords heard (the last is the current one) and, on the second row, the
  // suggestions (the first is the footswitch's).
  const int mode = static_cast<int>(std::lround(x->core->param(dev::P::PlayMode)));
  const bool anykey = mode == static_cast<int>(dev::PlayMode::AnyKey);
  const bool follow = mode == static_cast<int>(dev::PlayMode::Follow);
  std::array<const dev::ChordView*, 16> cards{};
  std::vector<dev::ChordView> trail;  // follow: heard + current
  if (anykey) {
    for (std::size_t i = 0; i < snap.any_table.size() && i < 16; ++i) cards[i] = &snap.any_table[i];
  } else if (follow) {
    trail = snap.heard;
    if (snap.follow_current) trail.push_back(*snap.follow_current);
    const std::size_t from = trail.size() > 8 ? trail.size() - 8 : 0;
    for (std::size_t i = from; i < trail.size(); ++i) cards[i - from] = &trail[i];
    for (std::size_t i = 0; i < snap.suggestions.size() && i < 8; ++i)
      cards[8 + i] = &snap.suggestions[i];
  } else {
    for (std::size_t i = 0; i < snap.chords.size() && i < 16; ++i) cards[i] = &snap.chords[i];
  }
  {
    t_atom m;
    atom_setsym(&m, gensym(anykey ? "anykey" : follow ? "follow" : "progression"));
    outlet_anything(x->info_out, gensym("strip"), 1, &m);
  }
  for (std::size_t i = 0; i < 16; ++i) {
    t_atom c[4];
    atom_setlong(&c[0], static_cast<t_atom_long>(i));
    const auto* v = cards[i];
    const std::string sym = v ? v->symbol : "", rn = v ? v->roman : "";
    atom_setsym(&c[1], gensym((x->roman_first ? rn : sym).c_str()));
    atom_setsym(&c[2], gensym((x->roman_first ? sym : rn).c_str()));
    atom_setlong(&c[3], v && v->locked ? 1 : 0);
    outlet_anything(x->info_out, gensym("cell"), 4, c);
  }
  // Alternatives ("alts <count> <showing>"), undo / redo ("history <can undo> <can redo>") and
  // the ratings logged ("ratings <n>").
  t_atom two[2];
  atom_setlong(&two[0], snap.options);
  atom_setlong(&two[1], snap.option);
  outlet_anything(x->info_out, gensym("alts"), 2, two);
  atom_setlong(&two[0], snap.can_undo ? 1 : 0);
  atom_setlong(&two[1], snap.can_redo ? 1 : 0);
  outlet_anything(x->info_out, gensym("history"), 2, two);
  atom_setlong(&two[0], snap.ratings);
  outlet_anything(x->info_out, gensym("ratings"), 1, two);
  // The favourites menu (ADR 0028), rebuilt when it changed: "favs clear", then one
  // "favs append <name>" per favourite, newest first.
  if (!x->shown_favs || *x->shown_favs != snap.favourites) {
    t_atom m;
    atom_setsym(&m, gensym("clear"));
    outlet_anything(x->info_out, gensym("favs"), 1, &m);
    for (const auto& name : snap.favourites) {
      t_atom a[2];
      atom_setsym(&a[0], gensym("append"));
      atom_setsym(&a[1], gensym(name.c_str()));
      outlet_anything(x->info_out, gensym("favs"), 2, a);
    }
    delete x->shown_favs;
    x->shown_favs = new std::vector<std::string>(snap.favourites);
  }
  // The user's taste (ADR 0027), as the Model tab shows it: "taste <text>". (Built here: a
  // Max message box only fills in "$2" standing alone, not inside "($2%".)
  {
    const std::string text =
        snap.ratings == 0 ? std::string("Your taste: no ratings yet, so the model is unbiased")
                          : "Your taste: " + std::to_string(snap.ratings) +
                                (snap.ratings == 1 ? " rating" : " ratings") + ", influence " +
                                std::to_string(std::lround(snap.taste * 100)) + "%";
    t_atom a;
    atom_setsym(&a, gensym(text.c_str()));
    outlet_anything(x->info_out, gensym("taste"), 1, &a);
  }
  static constexpr std::array<const char*, 12> kNames = {"C",  "D♭", "D",  "E♭", "E",  "F",
                                                         "F♯", "G",  "A♭", "A",  "B♭", "B"};
  std::string status = !snap.model_loaded ? "Markov fallback: no model found"
                       : snap.fallback    ? "Markov fallback: the model returned nothing"
                                          : "model " + snap.model_version;
  if (snap.transposed)
    status += std::string("  ·  playing in ") +
              kNames[static_cast<std::size_t>(snap.sounding_tonic % 12)];
  static constexpr std::array<const char*, 5> kTension = {"", "7ths", "9ths", "13ths", "altered"};
  if (snap.tension > 0)
    status += std::string("  ·  tension ") + kTension[static_cast<std::size_t>(snap.tension)];
  if (!snap.any_table.empty())  // any-key mode: the strip is not what plays; name the chord
    status += snap.any_chord.empty() ? std::string("  ·  any-key: play any key")
                                     : "  ·  any-key ▸ " + snap.any_chord;
  if (!snap.follow_chord.empty() || !snap.suggestions.empty()) {  // follow mode
    status += "  ·  follow " + (snap.follow_chord.empty() ? std::string("…") : snap.follow_chord);
    for (std::size_t i = 0; i < snap.suggestions.size(); ++i)
      status += (i == 0 ? " → " : " · ") + snap.suggestions[i].symbol;
  }
  if (snap.options > 1)
    status +=
        "  ·  alternative " + std::to_string(snap.option + 1) + "/" + std::to_string(snap.options);
  t_atom st;
  atom_setsym(&st, gensym(status.c_str()));
  outlet_anything(x->info_out, gensym("status"), 1, &st);
  t_atom a;
  atom_setlong(&a, snap.fallback ? 1 : 0);
  outlet_anything(x->info_out, gensym("fallback"), 1, &a);
  atom_setlong(&a, snap.model_loaded ? 1 : 0);
  outlet_anything(x->info_out, gensym("model"), 1, &a);
}

static void cg_state(t_chordgen* x) {
  const std::string b64 = dev::base64_encode(x->core->save());
  t_atom a;
  atom_setsym(&a, gensym(b64.c_str()));
  outlet_anything(x->info_out, gensym("state"), 1, &a);
}

// What the device sees of the host (shown under the chord strip): the raw ITM readings on
// the main thread, and what the audio thread last saw.
static void cg_transport(t_chordgen* x) {
  t_atom a[6];
  const double res = itm_getresolution();
  atom_setlong(&a[0], x->itm ? itm_getstate(x->itm) : -1);
  atom_setfloat(&a[1], x->itm && res > 0 ? itm_getticks(x->itm) / res : -1.0);
  atom_setfloat(&a[2], host_tempo(x));
  atom_setlong(&a[3], x->last_playing->load());
  atom_setfloat(&a[4], x->last_ppq->load());
  atom_setlong(&a[5], static_cast<t_atom_long>(x->blocks->load()));
  outlet_anything(x->info_out, gensym("transport"), 6, a);
}

// Parameters the engine changed itself (key switch G1 toggles latch): "paramout <id> <v>",
// which the patcher sets on the Live control without sending it back.
static void cg_param_echo(t_chordgen* x) {
  for (int i = 0; i < dev::kNumParams; ++i) {
    const float v = x->core->param(static_cast<dev::P>(i));
    auto& shown = x->shown_params[static_cast<std::size_t>(i)];
    if (v == shown) continue;
    shown = v;
    t_atom a[2];
    atom_setsym(&a[0], gensym(std::string(dev::kParams[static_cast<std::size_t>(i)].id).c_str()));
    atom_setfloat(&a[1], v);
    outlet_anything(x->info_out, gensym("paramout"), 2, a);
  }
}

static void cg_poll(t_chordgen* x) {  // qelem (main thread): after publishes and edits
  if (!x->core) return;
  if (++x->polls % 5 == 0) cg_transport(x);
  const auto snap = x->core->snapshot();
  if (snap.serial != x->shown_serial || snap.version != x->shown_version) {
    cg_dump(x);  // a new progression, a lock from a key switch, another alternative
    cg_state(x);
    x->edited = false;
  } else if (snap.sounding_tonic != x->shown_tonic) {
    cg_dump(x);  // a progression key moved the key heard: show the chords in it
  } else if (x->edited) {
    cg_state(x);
    x->edited = false;
  }
  // The card lit: the chord sounding (progression modes) or the chord heard (follow).
  const int mode = static_cast<int>(std::lround(x->core->param(dev::P::PlayMode)));
  int want = snap.playing;
  if (mode == static_cast<int>(dev::PlayMode::AnyKey))
    want = -1;
  else if (mode == static_cast<int>(dev::PlayMode::Follow))
    want = snap.follow_current ? std::min<int>(static_cast<int>(snap.heard.size()), 7) : -1;
  if (want != x->shown_lit) {
    auto lit = [x](int cell, bool on) {  // "lit <cell> <0|1>"
      if (cell < 0 || cell >= 16) return;
      t_atom a[2];
      atom_setlong(&a[0], cell);
      atom_setlong(&a[1], on ? 1 : 0);
      outlet_anything(x->info_out, gensym("lit"), 2, a);
    };
    if (x->shown_lit == -2)  // first poll: clear every cell
      for (int i = 0; i < 16; ++i) lit(i, false);
    else
      lit(x->shown_lit, false);
    lit(want, true);
    x->shown_lit = want;
  }
  cg_param_echo(x);
}

// "probe": perform calls, sample rate, transport state and position (for troubleshooting).
static void cg_probe(t_chordgen* x) {
  t_atom a[5];
  atom_setlong(&a[0], static_cast<t_atom_long>(x->blocks->load()));
  atom_setfloat(&a[1], x->sr);
  atom_setlong(&a[2], x->last_playing->load());
  atom_setfloat(&a[3], x->last_ppq->load());
  atom_setlong(&a[4], x->itm ? 1 : 0);
  outlet_anything(x->info_out, gensym("probe"), 5, a);
}

static void cg_init(t_chordgen* x) {  // device loaded: a new device starts with a progression
  if (x->core && x->core->snapshot().chords.empty()) x->core->request(dev::kGenerate);
}

// "restore <base64>". A new device's empty state arrives as a bare "restore" (or a number):
// nothing to restore, and not an error.
static void cg_restore(t_chordgen* x, t_symbol*, long argc, t_atom* argv) {
  if (argc < 1 || atom_gettype(argv) != A_SYM) return;
  t_symbol* s = atom_getsym(argv);
  if (!x->core || !s || !*s->s_name) return;
  const auto json = dev::base64_decode(s->s_name);
  try {
    if (!json) throw std::runtime_error("not base64");
    x->core->load(*json);
  } catch (const std::exception& e) {
    object_error(reinterpret_cast<t_object*>(x), "could not restore state: %s", e.what());
  }
}

static void cg_ui_tick(t_chordgen* x) {  // scheduler: defer the refresh to the main thread
  qelem_set(x->qelem);
  clock_fdelay(x->ui_clock, 100.0);
}

static void cg_generate(t_chordgen* x) {
  if (x->core) x->core->request(dev::kGenerate);
}
static void cg_reroll(t_chordgen* x) {
  if (x->core) x->core->request(dev::kReroll);
}

static void cg_param(t_chordgen* x, t_symbol*, long ac, t_atom* av) {
  if (!x->core || ac < 2 || atom_gettype(av) != A_SYM) return;
  const std::string id = atom_getsym(av)->s_name;
  for (int i = 0; i < dev::kNumParams; ++i)
    if (dev::kParams[static_cast<std::size_t>(i)].id == id) {
      const auto v = static_cast<float>(atom_getfloat(av + 1));
      x->core->set_param(static_cast<dev::P>(i), v);
      x->shown_params[static_cast<std::size_t>(i)] = x->core->param(static_cast<dev::P>(i));
      return;
    }
  object_error(reinterpret_cast<t_object*>(x), "unknown parameter %s", id.c_str());
}

// "note <pitch> <velocity>" from [midiin] -> [midiparse]: slot keys (velocity 0 = release).
static void cg_note(t_chordgen* x, long pitch, long velocity) {
  if (x->core && pitch >= 0 && pitch < 128)
    x->core->note_in(static_cast<std::uint8_t>(pitch),
                     static_cast<std::uint8_t>(std::clamp<long>(velocity, 0, 127)));
}

// "cc <controller> <value>" from [midiparse]: CC1 mod wheel (tension), CC64 sustain (latch).
static void cg_cc(t_chordgen* x, long controller, long value) {
  if (x->core) x->core->control_in(static_cast<int>(controller), static_cast<int>(value));
}
// "bend <value>" from [midiparse]: 0..127 with 64 the centre (its default 7-bit output).
static void cg_bend(t_chordgen* x, double value) {
  if (x->core) x->core->bend_in(std::clamp((value - 64.0) / 64.0, -1.0, 1.0));
}

// Cards show the progression only in the progression modes: locks and auditions apply there.
static bool progression_cards(t_chordgen* x) {
  const int mode = static_cast<int>(std::lround(x->core->param(dev::P::PlayMode)));
  return mode != static_cast<int>(dev::PlayMode::AnyKey) &&
         mode != static_cast<int>(dev::PlayMode::Follow);
}

static void cg_lock(t_chordgen* x, long i, long on) {
  if (!x->core || !progression_cards(x)) return;
  x->core->set_lock(static_cast<int>(i), on != 0);
  x->edited = true;
  qelem_set(x->qelem);
}
static void cg_bass(t_chordgen* x, long i, long choice) {
  if (!x->core) return;
  auto snap = x->core->snapshot();
  if (i < 0 || i >= static_cast<long>(snap.chords.size())) return;
  auto o = snap.chords[static_cast<std::size_t>(i)].override_;
  o.bass = static_cast<chordgen::voicing::BassChoice>(std::clamp<long>(choice, -1, 3));
  x->core->set_override(static_cast<int>(i), o);
  x->edited = true;
}
static void cg_shift(t_chordgen* x, long i, long shift) {
  if (!x->core) return;
  auto snap = x->core->snapshot();
  if (i < 0 || i >= static_cast<long>(snap.chords.size())) return;
  auto o = snap.chords[static_cast<std::size_t>(i)].override_;
  o.shift = static_cast<std::int8_t>(std::clamp<long>(shift, -8, 8));
  x->core->set_override(static_cast<int>(i), o);
  x->edited = true;
}
static void cg_length(t_chordgen* x, long i, long sixteenths) {
  if (x->core) x->core->set_length(static_cast<int>(i), static_cast<int>(sixteenths));
  x->edited = true;
}

// ---- UI v1 (ADR 0025) -----------------------------------------------------------------------

static void cg_undo(t_chordgen* x) {
  if (x->core) x->core->request(dev::kUndo);
}
static void cg_redo(t_chordgen* x) {
  if (x->core) x->core->request(dev::kRedo);
}
static void cg_option(t_chordgen* x, long i) {  // an alternatives dot
  if (x->core) x->core->select_option(static_cast<int>(i));
}
static void cg_audition(t_chordgen* x, long i, long down) {  // a card pressed / released
  if (x->core && (down == 0 || progression_cards(x)))
    x->core->audition(static_cast<int>(i), down != 0);
}
static void cg_notice(t_chordgen* x, const std::string& text) {  // shown on the status line
  t_atom a;
  atom_setsym(&a, gensym(text.c_str()));
  outlet_anything(x->info_out, gensym("notice"), 1, &a);
}
static void cg_rate(t_chordgen* x, long rating) {  // 1 thumbs up, -1 down, 2 Keep
  if (!x->core) return;
  const bool ok = x->core->rate(static_cast<int>(rating));
  cg_notice(x, !ok           ? "nothing to rate yet"
               : rating == 2 ? "kept (logged to ratings.jsonl)"
               : rating > 0  ? "liked (logged to ratings.jsonl)"
                             : "disliked (logged to ratings.jsonl)");
  qelem_set(x->qelem);
}
static std::string progression_name(const dev::Snapshot& snap, const char* sep) {
  std::string name;
  for (const auto& c : snap.chords) name += (name.empty() ? "" : sep) + c.symbol;
  return name;
}
// "clip": the progression to the clip writer (sus_clip.js), "clip begin <beats> <name>",
// one "clip note <pitch> <start> <duration> <velocity>" per note, then "clip end".
static void cg_clip(t_chordgen* x) {
  if (!x->core) return;
  double length = 0;
  const auto notes = x->core->clip_notes(length);
  if (notes.empty()) {
    cg_notice(x, "nothing to write yet");
    return;
  }
  t_atom a[5];
  atom_setsym(&a[0], gensym("begin"));
  atom_setfloat(&a[1], length);
  atom_setsym(&a[2], gensym(progression_name(x->core->snapshot(), " ").c_str()));
  outlet_anything(x->info_out, gensym("clip"), 3, a);
  atom_setsym(&a[0], gensym("note"));
  for (const auto& n : notes) {
    atom_setlong(&a[1], n.pitch);
    atom_setfloat(&a[2], n.start);
    atom_setfloat(&a[3], n.duration);
    atom_setlong(&a[4], n.velocity);
    outlet_anything(x->info_out, gensym("clip"), 5, a);
  }
  atom_setsym(&a[0], gensym("end"));
  outlet_anything(x->info_out, gensym("clip"), 1, a);
}
// "midifile": the progression as a .mid file in ~/Music/sus, at the song's tempo.
static void cg_midifile(t_chordgen* x) {
  if (!x->core) return;
  const auto dir = dev::music_folder();
  const auto snap = x->core->snapshot();
  if (dir.empty() || snap.chords.empty()) {
    cg_notice(x, "nothing to save yet");
    return;
  }
  std::string name = progression_name(snap, "-");
  for (char& ch : name)
    if (ch == '/' || ch == '\\' || ch == ':' || ch == '*' || ch == '?' || ch == '"' || ch == '<' ||
        ch == '>' || ch == '|')
      ch = '_';  // a slash chord, or a character Windows forbids in file names
  char stamp[32];
  const std::time_t now = std::time(nullptr);
  std::tm local{};
#if defined(_WIN32)
  localtime_s(&local, &now);
#else
  localtime_r(&now, &local);
#endif
  std::strftime(stamp, sizeof stamp, "%Y%m%d-%H%M%S", &local);
  std::size_t cut = std::min<std::size_t>(name.size(), 80);
  while (cut > 0 && cut < name.size() && (static_cast<unsigned char>(name[cut]) & 0xC0) == 0x80)
    --cut;  // not inside a multi-byte character
  const auto path =
      dir / from_utf8(std::string("sus-") + stamp + "-" + name.substr(0, cut) + ".mid");
  try {
    std::filesystem::create_directories(dir);
    x->core->write_midi(path, host_tempo(x));
    cg_notice(x, "saved " + utf8(path));
  } catch (const std::exception& e) {
    cg_notice(x, std::string("could not save: ") + e.what());
  }
}
// "tempo <bpm>": Live's tempo from the Live API (any trailing number; out-of-range ignored).
static void cg_tempo(t_chordgen* x, t_symbol*, long argc, t_atom* argv) {
  for (long i = argc - 1; i >= 0; --i) {
    const long type = atom_gettype(argv + i);
    if (type != A_FLOAT && type != A_LONG) continue;
    const double bpm = atom_getfloat(argv + i);
    if (bpm >= 20.0 && bpm <= 999.0) x->live_tempo->store(bpm, std::memory_order_relaxed);
    return;
  }
}

// Favourites (ADR 0028): "favourite <i>" brings one back, "unfavourite <i>" removes it.
static void cg_favourite(t_chordgen* x, long i) {
  if (x->core) x->core->recall_favourite(static_cast<int>(i));
}
static void cg_unfavourite(t_chordgen* x, long i) {
  if (!x->core) return;
  try {
    if (x->core->remove_favourite(static_cast<int>(i))) cg_notice(x, "favourite removed");
  } catch (const std::exception& e) {
    cg_notice(x, std::string("could not remove: ") + e.what());
  }
  qelem_set(x->qelem);
}

// "resettaste": back to the unbiased model; the ratings file is archived, never deleted.
static void cg_resettaste(t_chordgen* x) {
  if (!x->core) return;
  try {
    const auto archived = x->core->reset_taste();
    cg_notice(x, archived.empty()
                     ? "no ratings yet: the model is already unbiased"
                     : "your taste was reset (ratings kept in " + utf8(archived.filename()) + ")");
  } catch (const std::exception& e) {
    cg_notice(x, std::string("could not reset: ") + e.what());
  }
  qelem_set(x->qelem);
}

static void cg_roman(t_chordgen* x, long on) {  // the cards' first line: Roman numerals or names
  x->roman_first = on != 0;
  if (x->core) cg_dump(x);
}

static void cg_assist(t_chordgen*, void*, long m, long a, char* s) {
  if (m == ASSIST_INLET)
    snprintf(
        s, 256,
        "init, generate, reroll, undo, redo, option, audition, rate, resettaste, clip, midifile, "
        "roman, "
        "param <id> <value>, note, cc, bend, lock, bass, shift, length, restore");
  else
    snprintf(s, 256, a == 0 ? "MIDI bytes (to midiout)" : "chords, locks, lengths, state, ...");
}

static void* cg_new(t_symbol*, long, t_atom*) {
  auto* x = static_cast<t_chordgen*>(object_alloc(s_class));
  if (!x) return nullptr;
  dsp_setup(reinterpret_cast<t_pxobject*>(x), 1);
  x->info_out = outlet_new(x, nullptr);
  x->midi_out = intout(x);
  x->clock = clock_new(x, reinterpret_cast<method>(cg_drain));
  x->qelem = qelem_new(x, reinterpret_cast<method>(cg_poll));
  x->itm = static_cast<t_itm*>(itm_getglobal());
  if (x->itm) itm_reference(x->itm);
  x->ui_clock = clock_new(x, reinterpret_cast<method>(cg_ui_tick));
  x->sr = 44100.0;
  x->host = new dev::HostClock();
  x->blocks = new std::atomic<std::uint64_t>(0);
  x->last_ppq = new std::atomic<double>(0.0);
  x->last_playing = new std::atomic<int>(0);
  x->shown_serial = 0;
  x->shown_version = 0;
  x->shown_tonic = -1;
  x->edited = false;
  x->polls = 0;
  x->ring = new Ring();
  x->events = new std::array<rh::Event, 4096>();
  x->roman_first = false;
  x->shown_lit = -2;
  x->sounding = new std::array<int, 128>();
  x->shown_favs = nullptr;  // none sent yet
  x->live_tempo = new std::atomic<double>(-1.0);
  x->core = nullptr;
  const auto app_data = dev::app_data_folder();
  const auto folder = dev::data_folder(app_data, module_path());
  const auto user = dev::user_folder(app_data);
  if (const int n = dev::adopt_old_user_files(app_data); n > 0)
    object_post(reinterpret_cast<t_object*>(x),
                "sus: kept your %d rating and favourite files "
                "from chordgen",
                n);
  dev::Resources res;
  res.model_dir = folder / "model";
  res.markov_json = folder / "markov.json";
  res.rhythm_json = folder / "rhythm_patterns.json";
  res.patterns_dir = folder / "patterns";
  if (!user.empty()) {
    res.ratings_jsonl = user / "ratings.jsonl";
    res.favourites_jsonl = user / "favourites.jsonl";
  }
  if (folder.empty()) {
    object_error(reinterpret_cast<t_object*>(x),
                 "sus data not found: keep the sus-data folder next to the sus~ external "
                 "(see the README)");
  } else {
    try {
      x->core = new dev::DeviceCore(res);
    } catch (const std::exception& e) {
      object_error(reinterpret_cast<t_object*>(x), "cannot load %s: %s", utf8(folder).c_str(),
                   e.what());
    }
  }
  // As the engine starts: only later changes it makes itself are echoed to Live (never the
  // defaults, which would overwrite a set's saved values before they arrive).
  for (int i = 0; i < dev::kNumParams; ++i)
    x->shown_params[static_cast<std::size_t>(i)] =
        x->core ? x->core->param(static_cast<dev::P>(i)) : 0.0f;
  if (x->core && !x->core->snapshot().model_loaded)
    object_warn(reinterpret_cast<t_object*>(x), "no model in %s: using the Markov fallback",
                utf8(folder / "model").c_str());
  clock_fdelay(x->ui_clock, 100.0);
  return x;
}

static void cg_free(t_chordgen* x) {
  dsp_free(reinterpret_cast<t_pxobject*>(x));
  if (x->clock) object_free(x->clock);
  if (x->ui_clock) object_free(x->ui_clock);
  if (x->qelem) qelem_free(x->qelem);
  if (x->itm) itm_dereference(x->itm);
  delete x->core;
  delete x->ring;
  delete x->host;
  delete x->blocks;
  delete x->last_ppq;
  delete x->last_playing;
  delete x->events;
  delete x->sounding;
  delete x->shown_favs;
  delete x->live_tempo;
}

extern "C" C74_EXPORT void ext_main(void*) {
  t_class* c =
      class_new("sus~", reinterpret_cast<method>(cg_new), reinterpret_cast<method>(cg_free),
                sizeof(t_chordgen), nullptr, A_GIMME, 0);
  class_addmethod(c, reinterpret_cast<method>(cg_dsp64), "dsp64", A_CANT, 0);
  class_addmethod(c, reinterpret_cast<method>(cg_generate), "generate", 0);
  class_addmethod(c, reinterpret_cast<method>(cg_generate), "bang", 0);
  class_addmethod(c, reinterpret_cast<method>(cg_reroll), "reroll", 0);
  class_addmethod(c, reinterpret_cast<method>(cg_param), "param", A_GIMME, 0);
  class_addmethod(c, reinterpret_cast<method>(cg_note), "note", A_LONG, A_LONG, 0);
  class_addmethod(c, reinterpret_cast<method>(cg_lock), "lock", A_LONG, A_LONG, 0);
  class_addmethod(c, reinterpret_cast<method>(cg_cc), "cc", A_LONG, A_LONG, 0);
  class_addmethod(c, reinterpret_cast<method>(cg_bend), "bend", A_FLOAT, 0);
  class_addmethod(c, reinterpret_cast<method>(cg_bass), "bass", A_LONG, A_LONG, 0);
  class_addmethod(c, reinterpret_cast<method>(cg_shift), "shift", A_LONG, A_LONG, 0);
  class_addmethod(c, reinterpret_cast<method>(cg_length), "length", A_LONG, A_LONG, 0);
  class_addmethod(c, reinterpret_cast<method>(cg_dump), "dump", 0);
  class_addmethod(c, reinterpret_cast<method>(cg_poll), "poll", 0);
  class_addmethod(c, reinterpret_cast<method>(cg_init), "init", 0);
  class_addmethod(c, reinterpret_cast<method>(cg_probe), "probe", 0);
  class_addmethod(c, reinterpret_cast<method>(cg_restore), "restore", A_GIMME, 0);
  class_addmethod(c, reinterpret_cast<method>(cg_assist), "assist", A_CANT, 0);
  class_addmethod(c, reinterpret_cast<method>(cg_undo), "undo", 0);
  class_addmethod(c, reinterpret_cast<method>(cg_redo), "redo", 0);
  class_addmethod(c, reinterpret_cast<method>(cg_option), "option", A_LONG, 0);
  class_addmethod(c, reinterpret_cast<method>(cg_audition), "audition", A_LONG, A_LONG, 0);
  class_addmethod(c, reinterpret_cast<method>(cg_rate), "rate", A_LONG, 0);
  class_addmethod(c, reinterpret_cast<method>(cg_clip), "clip", 0);
  class_addmethod(c, reinterpret_cast<method>(cg_midifile), "midifile", 0);
  class_addmethod(c, reinterpret_cast<method>(cg_roman), "roman", A_LONG, 0);
  class_addmethod(c, reinterpret_cast<method>(cg_resettaste), "resettaste", 0);
  class_addmethod(c, reinterpret_cast<method>(cg_favourite), "favourite", A_LONG, 0);
  class_addmethod(c, reinterpret_cast<method>(cg_tempo), "tempo", A_GIMME, 0);
  class_addmethod(c, reinterpret_cast<method>(cg_unfavourite), "unfavourite", A_LONG, 0);
  class_dspinit(c);
  class_register(CLASS_BOX, c);
  s_class = c;
}
