# sus

*Chords that are a little sus.*

A Max for Live MIDI effect that writes chord progressions and plays them. Put it in front of
any instrument, press **Generate**, and hold a key to hear it. It sends MIDI only, so it works
with any synth, piano or sampler.

## What you need

- macOS (Apple silicon or Intel), or Windows 10 or 11 (64-bit).
- Ableton Live 12 Suite, or Live 12 Standard with Max for Live.
- Writing into the Arrangement with **→ Clip** needs Live 12.1 or later. Session clips work in
  any Live 12.

## Install

### macOS

1. **Download** `sus-…-macos.zip` from the
   [Releases page](https://github.com/georgechond94/sus/releases) and unzip it. You get a
   folder called `sus`.
2. **Let macOS run it.** The device isn't signed by Apple, so macOS blocks a downloaded copy.
   Open Terminal and run this once (it assumes the folder is in Downloads):

   ```sh
   xattr -dr com.apple.quarantine ~/Downloads/sus
   ```

   If you skip this step, Live says that `sus~.mxo` can't be opened.
3. **Move the whole `sus` folder** into Live's User Library:
   `~/Music/Ableton/User Library/Presets/MIDI Effects/Max MIDI Effect/`. Any folder that Live's
   browser shows under Places also works. Keep the folder's contents together: the device finds
   its model in `sus-data`, next to it.
4. Continue with [Add it to a track](#add-it-to-a-track).

### Windows

1. **Download** `sus-…-windows.zip` from the
   [Releases page](https://github.com/georgechond94/sus/releases).
2. **Unblock it first.** Right-click the zip, choose **Properties**, tick **Unblock** if it's
   shown, and press OK. Then right-click › **Extract All**. You get a folder called `sus`.
3. **Move the whole `sus` folder** into Live's User Library:
   `Documents\Ableton\User Library\Presets\MIDI Effects\Max MIDI Effect\`. Any folder that
   Live's browser shows under Places also works. Keep the folder's contents together: the device
   finds its model in `sus-data`, next to it.
4. Continue with [Add it to a track](#add-it-to-a-track).

### Add it to a track

In Live's browser, open **User Library › Presets › MIDI Effects › Max MIDI Effect › sus**
and drag **sus.amxd** onto a MIDI track, before the instrument.

To update, replace the folder with the new one. Your ratings and favourites live elsewhere (see
[Your files](#your-files)), so an update keeps them.

## First sound

1. Press **Generate** (the amber button). Four chords appear as cards.
2. Hold **C3** (middle C) on your keyboard, or put a C3 note in a clip. The progression plays
   with the chosen rhythm for as long as the key is held. Other keys transpose it: D3 plays it
   a tone up, G2 a fourth down.
3. Don't like it? Press **Generate** again, or **Re-roll** to keep the locked chords and
   replace the rest. **Undo** and **Redo** step back and forward through the last 50 changes.

## The panel

**Left: actions**

- **Generate / Re-roll / Undo / Redo**, as above.
- **Like / Nah / Keep** rate the progression on screen. They teach the device your taste (see
  [Your taste](#your-taste-and-favourites)). Keep also saves it as a favourite.
- **→ Clip** writes the progression as a MIDI clip: the same notes the device plays, rhythm and
  bass included.
  - **Session view:** it goes into the selected slot, or the first empty slot below it.
  - **Arrangement view:** it goes on the selected MIDI track, at the playhead's bar.
  - It never overwrites a clip. Put the clip on another track: on the track sus is on, its notes
    would play sus's own keys.
- **.mid** saves a MIDI file to your Music folder, in `sus` (see [Your files](#your-files)),
  at the song's tempo.
- **Names / Roman** chooses whether the cards show chord names or Roman numerals first.

**Middle: cards and keyboard**

- Each card is one chord. Press a card to hear that chord on its own.
- The **padlock** in a card's bottom-right corner locks it. Locked chords stay when you
  Re-roll, and new progressions are built around them.
- The **dots** above the cards are alternatives: other progressions from the same generation.
  Click one to switch to it.
- The keyboard below shows every note the device sends. Its colours mark the key zones.

**Right: tabs**

| Tab | What it sets |
| --- | --- |
| Generate | Key, mode, style, complexity, surprise, number of chords, chord lengths, bars, pace |
| Voicing | How each chord is spread over the keys: voicing type, number of voices, register, voice leading, the bass line and its MIDI channel |
| Rhythm | The pattern (sustain, pulses, comping styles, arpeggios, strums), push, feel, swing, strum, density, variation, sustain pedal |
| Dynamics | Velocity, accent, build/swell/fade, humanise, gate, legato |
| Play | Play mode, latch, key zones, and what velocity, mod wheel and pitch bend do |
| Model | Style strength, your taste, favourites |

Every control can be automated and MIDI-mapped like any Live parameter. The progression, its
locks and your settings are saved with the Live set.

## Play modes (Play tab)

| Mode | You play | You hear |
| --- | --- | --- |
| **progression** (default) | Hold a key | The whole progression, transposed to that key, while you hold it |
| **slot** | Keys from C3 up, one per chord (chromatic or white keys only) | That chord, with the rhythm while held |
| **sequencer** | Nothing: press Play in Live | The progression loops in time with Live's transport |
| **any-key** | Any key from C3 up | A chord on that root that fits the key, the style and what you just played |
| **follow** | Your own chords | Your notes pass through, and the cards suggest the next chord. B1 (or the soft pedal) plays the top suggestion |

**Latch** keeps the progression playing after you let go. Press the key again to stop it.

## Key zones

With **Key zones** on (the default), the lowest octaves control the device:

| Keys | Do |
| --- | --- |
| C1 | Re-roll the unlocked chords |
| D1 / E1 | Next / previous alternative |
| F1 | Lock or unlock the chord playing now |
| G1 | Latch on or off |
| A1 | Panic: all notes off |
| B1 | Follow mode: play the suggested chord |
| C2–B2 | Hold one to make it the bass of the chord (live slash chords) |
| C3 and up | The chord keys |

Turn Key zones off to make every key a chord key.

## Expression

- **Velocity** plays louder or softer. It can also widen the voicing or brighten the chord
  (Play tab, Velocity shapes).
- **Mod wheel** adds tension to the chord playing: 7th, then 9th, 13th and altered.
- **Pitch bend:** a flick down swaps a dominant chord for its tritone substitute. A flick up
  plays the secondary dominant of the next chord. Either takes effect at the next chord change.
- **Sustain pedal** latches while it is held.

## Your taste and favourites

Everyone starts with the same unbiased model. **Like**, **Nah** and **Keep** teach your copy
of the device what you prefer: more of what you like, less of what you don't. The **Model** tab
shows how many ratings you've given and how much they influence the choices. **Reset my taste**
goes back to the unbiased model (your old ratings are archived, not deleted).

**Keep** also adds the progression to **Favourites** in the Model tab. Choose one from the menu
to bring it back (Undo returns to what you had). **Remove** deletes the one chosen. Favourites
are kept when you reset your taste.

## Your files

Everything the device writes about you stays on your computer, in
`~/Library/Application Support/sus/` on macOS or `%APPDATA%\sus\` on Windows (paste that
into Explorer's address bar):

- `ratings.jsonl`: your Like / Nah / Keep ratings. Archived copies are named
  `ratings-<date>.jsonl`.
- `favourites.jsonl`: your favourites.

MIDI files go to `~/Music/sus/` on macOS, or `Music\sus` in your user folder on Windows.

## Troubleshooting

- **"sus~.mxo can't be opened" or the device is blank:** run the `xattr` command from
  Install step 2 on the folder, then restart Live.
- **Windows: the device is blank or says `sus~` can't be found:** the zip was extracted
  without unblocking it. Delete the folder, unblock the zip (Install step 2) and extract it
  again, then restart Live.
- **"sus data not found"** in Live's Max window: `sus-data` isn't next to the external
  (`sus~.mxo` or `sus~.mxe64`). Put the whole folder back together.
- **No sound:** check that an instrument sits after sus on the track, and that the track
  is armed or set to monitor In.
- **Stuck notes:** press A1 (panic), or turn the device off and on.
- **After an update, a new button or message doesn't work:** Live loads the device's engine
  once per session. Quit and reopen Live.

## Uninstall

Delete the `sus` folder from the User Library. To also forget your ratings and
favourites, delete `~/Library/Application Support/sus/` (macOS) or `%APPDATA%\sus\`
(Windows).
