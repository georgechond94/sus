// The device's engine core (ADR 0015): parameters, a worker thread that generates, voices and
// arranges progressions, the audio-thread player, and state save/restore. The Max external
// is a thin wrapper around this class; a JUCE plugin could wrap it the same way.
//
// Threads:
//  - any thread (incl. audio, for automation and key switches): set_param, param, request
//  - audio thread: process (no allocation, no locks)
//  - main/UI thread: snapshot, set_lock, set_override, set_length, save, load
//  - worker thread (owned): generation, voicing, arranging, publishing
#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <thread>
#include <vector>

#include "core/chord.hpp"
#include "device/fallback.hpp"
#include "device/params.hpp"
#include "device/player.hpp"
#include "device/rhythm_table.hpp"
#include "device/spsc.hpp"
#include "generator/composer.hpp"
#include "rhythm/rhythm.hpp"
#include "voicing/voicing.hpp"

namespace chordgen::device {

struct Resources {
  std::filesystem::path model_dir;         // export folder (weights.bin, vocab.json, ...); optional
  std::filesystem::path markov_json;       // fallback generator (required)
  std::filesystem::path rhythm_json;       // harmonic-rhythm patterns for the fallback (optional)
  std::filesystem::path patterns_dir;      // presets/patterns (required)
  std::filesystem::path ratings_jsonl;     // where thumbs and Keep are logged (optional)
  std::filesystem::path favourites_jsonl;  // the progressions kept (optional; ADR 0028)
};

enum Command : std::uint32_t {
  kGenerate = 1,         // a new progression
  kReroll = 2,           // new chords where not locked
  kRevoice = 4,          // same chords, re-voiced / re-arranged (after a parameter or edit)
  kRestore = 8,          // publish the state just loaded, as a new progression
  kNextAlt = 16,         // the next alternative of the last generation (key switch D1)
  kPrevAlt = 32,         // the previous one (E1)
  kLockCurrent = 64,     // lock / unlock the chord that is playing (F1)
  kExpress = 128,        // the mod wheel's tension level may have changed
  kBend = 256,           // a pitch-bend gesture: substitute the next chord once
  kAnyPlayed = 512,      // an any-key chord was struck: the next table follows it
  kFollow = 1024,        // follow mode: the player's held notes changed
  kUndo = 2048,          // back to the progression before the last generation (or switch)
  kRedo = 4096,          // forward again
  kSelectOption = 8192,  // the alternative chosen in the UI (select_option)
  kFavourite = 16384,    // bring back a kept progression (recall_favourite)
};

// A note of the progression written out (a clip or a MIDI file): beats from the loop start.
struct ClipNote {
  int channel = 0;
  int pitch = 60;
  double start = 0.0;
  double duration = 0.25;
  int velocity = 100;
};

// Follow mode's footswitch key (B1, with key zones on) and controller (CC67, soft pedal).
inline constexpr int kFootswitchKey = 47;
inline constexpr int kFootswitchCC = 67;

// Audio -> worker: an any-key chord as struck (ADR 0023).
struct AnyPlayed {
  std::optional<Chord> chord;
  voicing::Voicing voicing{};
};

// Key zones (Live's octave naming, C3 = MIDI 60), when the "key_zones" parameter is on:
// C1-B1 key switches, C2-B2 bass override, C3 and up the chord keys (docs/DESIGN.md).
inline constexpr int kSwitchZone = 36;  // C1
inline constexpr int kBassZone = 48;    // C2
inline constexpr int kChordZone = 60;   // C3

struct ChordView {
  Chord chord;
  std::string symbol;  // in the current key, e.g. "D7/F♯"
  std::string roman;   // its Roman numeral, e.g. "V7/V"
  bool locked = false;
  voicing::ChordOverride override_{};
};

struct Snapshot {
  std::vector<ChordView> chords;
  std::uint64_t seed = 0;
  std::uint64_t serial = 0;  // last published program
  bool fallback = false;     // the last generation used the Markov fallback
  bool model_loaded = false;
  std::string model_version;
  int sounding_tonic = 0;     // the key heard: a playing progression key's, else the Key param
  bool transposed = false;    // a progression key is playing it in another key
  std::uint64_t version = 0;  // changes with anything the strip shows (chords, locks, ...)
  int playing = -1;           // the chord sounding now (0-based), or -1
  int options = 0;            // the last generation's alternatives, the chosen one included
  int option = 0;             // which of them is showing
  int tension = 0;            // the mod wheel's tension level heard (0 = as written)
  // Any-key mode: the last chord struck ("" before the first) and the chord each root plays
  // next (from the tonic up; empty outside any-key mode).
  std::string any_chord;
  std::vector<ChordView> any_table;
  // Follow mode: the chord recognised in what is played ("" before the first) and the likeliest
  // next chords, best first (the footswitch plays the first); empty outside follow mode.
  std::string follow_chord;
  std::optional<ChordView> follow_current;  // the same chord in full
  std::vector<ChordView> suggestions;
  // Any-key and follow: the chords heard before the current one (oldest first, at most 8).
  std::vector<ChordView> heard;
  bool can_undo = false;
  bool can_redo = false;
  int ratings = 0;   // ratings in the user's taste profile (ADR 0027)
  double taste = 0;  // how much the taste can move a choice now, 0..1
  // The progressions kept (Keep), newest first, named in the current key (ADR 0028).
  std::vector<std::string> favourites;
};

class DeviceCore {
 public:
  explicit DeviceCore(const Resources& res);  // loads everything; throws on missing essentials
  ~DeviceCore();
  DeviceCore(const DeviceCore&) = delete;
  DeviceCore& operator=(const DeviceCore&) = delete;

  // Any thread. Voicing and arrangement parameters trigger a re-voice; the rest apply live.
  void set_param(P id, float value);
  float param(P id) const;
  void request(std::uint32_t commands);

  // One producer thread (e.g. Max's scheduler): a key from the host (velocity 0 = release).
  // Played at the start of the next audio block. Wait-free.
  void note_in(std::uint8_t note, std::uint8_t velocity) { keys_in_.push({note, velocity}); }
  // Any thread: a controller (CC1 mod wheel -> tension, CC64 sustain -> latch while held;
  // others ignored) and pitch bend (-1..1; past half-way down or up is a gesture, which
  // re-arms once the wheel is back near the centre). Wait-free.
  void control_in(int controller, int value);
  void bend_in(double value);

  // Audio thread.
  int process(const Transport& t, std::span<rhythm::Event> out);

  // Main thread.
  Snapshot snapshot() const;
  void set_lock(int index, bool locked);
  void set_override(int index, voicing::ChordOverride o);
  void set_length(int index, int sixteenths);  // a chord's length (custom harmonic rhythm)
  std::string save() const;                    // JSON
  void load(const std::string& json);          // throws on bad input; publishes
  // Main thread: the UI.
  void select_option(int index);  // one of the generation's alternatives (0-based)
  // Favourites (ADR 0028), indexed as Snapshot::favourites (newest first). Recalling replaces
  // the progression (undoable); removing rewrites the file.
  void recall_favourite(int index);
  bool remove_favourite(int index);
  void audition(int index, bool down);  // any thread: chord `index` sounds while down
  // Logs the progression with every setting to ratings.jsonl: +1 thumbs up, -1 down, 2 Keep.
  // Returns false when there is no file or nothing to rate.
  bool rate(int rating);
  // Starts the taste over from the unbiased model: the ratings file is archived next to it
  // (ratings-<date>.jsonl), never deleted. Returns the archive's path (empty: nothing to reset).
  std::filesystem::path reset_taste();
  // The progression as notes, one loop (`length` beats), as the device would play it.
  std::vector<ClipNote> clip_notes(double& length) const;
  // The same as a standard MIDI file (format 0, 480 ticks a beat, at `tempo`). Throws on I/O.
  void write_midi(const std::filesystem::path& path, double tempo) const;
  // Blocks until the worker has nothing left to do (tests, offline rendering; not audio).
  void wait_idle() const;
  // Tests only: runs on the worker after a progression is generated, before it is committed.
  void set_before_commit(std::function<void()> hook) { before_commit_ = std::move(hook); }

 private:
  struct State {
    std::vector<Chord> chords;
    std::vector<bool> locked;
    std::vector<voicing::ChordOverride> overrides;
    std::uint64_t seed = 0;
    bool fallback = false;
    // The last generation's best progressions (options[option] is the one in use) and the
    // locks they were made around: switching is only valid while those locks are unchanged.
    std::vector<std::vector<Chord>> options;
    std::vector<bool> options_locked;
    int option = 0;
    std::vector<double> taste_reference;  // the options' typical features (ADR 0027)
  };
  void worker();
  void handle(std::uint32_t commands);
  bool generate(bool reroll);    // false: superseded by a load or an edit while it ran
  bool switch_option(int step);  // false: nothing to switch to (a re-roll is queued instead)
  void lock_current();
  void push_undo();               // the state before a change of progression (caller holds mutex_)
  void bend_once(int direction);  // worker: substitute the chord after the playing one
  void route_keys(std::size_t n, Keys& keys);  // audio thread: zones and key switches
  void publish(bool restart);
  // Any-key: the chord on every root after the chords played, voiced on from the last one.
  void build_any(const State& s, int tonic, const rhythm::Pattern& pattern,
                 const rhythm::ArrangeOptions& opts, Program& w);
  // Follow: the suggested next chords, and the first one voiced for the footswitch.
  void build_follow(const State& s, int tonic, const rhythm::Pattern& pattern,
                    const rhythm::ArrangeOptions& opts, Program& w);
  // Worker: a chord heard (recognised or played by the footswitch). Same root as the current
  // one: it refines it; else the current one joins the history. True when it changed.
  bool hear(const Chord& c);
  // The voicing for a velocity level, relative to the neutral voicings' mean span and pitch.
  voicing::Params level_params(int level, double span, double mean) const;
  gen::Request make_request(const State& s, bool reroll) const;
  voicing::Params voicing_params() const;
  rhythm::ArrangeOptions arrange_options(const State& s) const;
  rhythm::PerformParams perform_params() const;  // audio thread: reads atomics only
  static bool affects_arrangement(P id);
  static bool affects_any(P id);  // the any-key table (generation controls)

  std::array<std::atomic<float>, kNumParams> params_{};
  std::unique_ptr<gen::Composer> composer_;
  std::string model_version_;
  MarkovFallback fallback_;
  std::optional<RhythmTable> rhythm_table_;
  std::vector<rhythm::Pattern> patterns_;
  voicing::VoicingEngine voicer_;

  mutable std::mutex mutex_;  // guards state_ (main thread <-> worker; never the audio thread)
  State state_;
  std::uint64_t edits_ = 0;  // lock/override/length changes (guarded by mutex_)
  std::uint64_t loads_ = 0;  // restored states (guarded by mutex_)
  std::function<void()> before_commit_;
  std::uint64_t next_seed_ = 1;

  TripleBuffer<Program> programs_;
  std::uint64_t serial_ = 0;
  std::atomic<std::uint64_t> published_{0};
  std::atomic<std::uint64_t> rhythm_seed_{1};  // the progression's seed, for the audio thread
  Player player_{programs_};
  Spsc<KeyEvent, 512> keys_in_;
  std::array<KeyEvent, 128> keys_block_{};  // audio thread: this block's keys
  std::atomic<int> heard_tonic_{-1};        // audio -> UI: tonic of a playing key, or -1
  std::atomic<int> playing_{-1};            // audio -> UI and worker: the sounding chord
  std::atomic<std::uint64_t> version_{0};   // bumped with every change the strip shows
  std::array<KeyEvent, 128> chord_keys_{};  // audio thread: this block's chord-zone keys
  std::array<int, 12> bass_held_{};         // audio thread: held bass keys, in press order
  int n_bass_held_ = 0;
  // Expression (ADR 0022).
  std::atomic<int> mod_{0};                // CC1
  std::atomic<bool> pedal_{false};         // CC64: latch while down
  std::atomic<bool> bend_armed_{true};     // the wheel was back near the centre
  std::atomic<int> bend_gesture_{0};       // the last gesture, for the worker
  std::atomic<int> tension_{0};            // tension level in the published program
  std::atomic<std::uint64_t> adopted_{0};  // audio -> worker: the program playing
  // Worker only: the bend substitution in effect until the program carrying it is playing;
  // revert_after_ (read by wait_idle) is that program's serial.
  int bend_k_ = -1;
  std::optional<Chord> bend_chord_;
  std::atomic<std::uint64_t> revert_after_{0};
  // Any-key (ADR 0023). Audio thread: the presses already reported. Worker: the chords played
  // (the last 8) and the last one's voicing. Guarded by mutex_: the table and the last chord.
  Spsc<AnyPlayed, 64> any_in_;
  std::uint32_t any_reported_ = 0;
  std::vector<Chord> any_history_;
  std::optional<voicing::Voicing> any_prev_;
  std::uint64_t any_count_ = 0;
  std::vector<Chord> any_table_;
  std::optional<Chord> any_last_;
  // Follow (ADR 0024). Audio thread: the footswitch controller (any thread writes) and what
  // was last seen of it, and the mode last block (entering follow resets the worker's notes).
  // Worker: the held notes; guarded by mutex_: the current chord and the suggestions.
  Spsc<KeyEvent, 512> follow_in_;
  std::atomic<int> foot_{0};
  int foot_seen_ = 0;
  PlayMode last_mode_ = PlayMode::Sequencer;
  std::array<bool, 128> follow_held_{};
  std::optional<Chord> follow_current_;
  std::vector<Chord> follow_suggest_;
  std::vector<Chord> any_heard_;  // a copy of the history for the UI (guarded by mutex_)
  // UI (guarded by mutex_): generations to go back and forward to, the last arrangement
  // published (for clips and files), the ratings file and its line count.
  std::vector<State> undo_, redo_;
  rhythm::Arrangement last_arr_{};
  std::filesystem::path ratings_path_;
  int ratings_ = 0;
  // The user's taste (ADR 0027): the ratings (mutex_), and the worker's fit of them.
  std::vector<gen::TasteRating> taste_ratings_;
  bool taste_dirty_ = true;
  gen::Taste taste_;
  std::atomic<int> option_target_{0};
  std::atomic<int> favourite_target_{-1};
  // Favourites, oldest first as in the file (mutex_).
  std::filesystem::path favourites_path_;
  std::vector<std::vector<Chord>> favourites_;
  void keep_favourite(const std::vector<Chord>& chords);  // caller holds mutex_
  void write_favourites();                                // caller holds mutex_
  std::atomic<int> audition_{-1};                         // slot sounding from the UI, or -1
  bool revert_due() const {
    const auto r = revert_after_.load(std::memory_order_acquire);
    return r != 0 && adopted_.load(std::memory_order_acquire) >= r;
  }

  std::atomic<std::uint32_t> pending_{0};
  std::atomic<bool> busy_{false};
  std::atomic<bool> quit_{false};
  std::thread thread_;
};

}  // namespace chordgen::device
