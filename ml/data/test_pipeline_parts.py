from __future__ import annotations

import pytest
from hypothesis import given
from hypothesis import strategies as st

from ml.core.chord import EXTENSIONS, QUALITIES, Chord, Quality
from ml.core.codec import decode_chords, encode_chords, harmony_key
from ml.core.controls import HarmonicRhythm
from ml.core.key import Mode
from ml.data import labels, segment
from ml.data.keys import detect_key, parse_key_text
from ml.data.parse_chord import parse_chord
from ml.data.pipeline import group_key, split_of
from ml.data.records import RawSong

Q = Quality
chords_st = st.lists(
    st.builds(
        Chord,
        degree=st.integers(0, 11),
        quality=st.sampled_from(QUALITIES),
        extensions=st.sets(st.sampled_from(EXTENSIONS)).map(tuple),
        bass=st.one_of(st.none(), st.integers(0, 11)),
        duration=st.one_of(st.none(), st.integers(1, 64)),
    ),
    max_size=16,
)


@given(chords_st)
def test_codec_roundtrip(chords: list[Chord]) -> None:
    assert decode_chords(encode_chords(chords)) == chords


def test_harmony_key_ignores_durations() -> None:
    a = [Chord(0, Q.MAJ, duration=8), Chord(7, Q.DOM7, duration=8)]
    b = [Chord(0, Q.MAJ, duration=16), Chord(7, Q.DOM7)]
    assert harmony_key(a) == harmony_key(b)


def test_collapse_sums_durations_and_respects_section_starts() -> None:
    c = [Chord(0, Q.MAJ, duration=8)] * 2 + [
        Chord(0, Q.MAJ, duration=4),
        Chord(5, Q.MAJ, duration=8),
    ]
    out, starts = segment.collapse(c, [True, False, True, False])
    assert [x.duration for x in out] == [16, 4, 8]
    assert starts == [True, True, False]


def test_windows_are_2_to_16_chords_and_split_on_repetition() -> None:
    loop = [Chord(d, Q.MAJ) for d in (0, 7, 9, 5)]
    song = loop * 6  # 24 chords, a 4-chord period (two loops make the 8-chord period)
    ws = segment.windows(song, [True] + [False] * 23)
    assert ws
    assert all(2 <= len(w) <= 16 for w in ws)
    assert any(len(w) == 8 for w in ws)


def test_complexity_scores() -> None:
    major = Mode.MAJOR
    assert labels.chord_complexity(Chord(0, Q.MAJ), major) == 0
    assert labels.chord_complexity(Chord(7, Q.DOM7), major) == 1
    g7alt = parse_chord("G7alt")
    assert g7alt is not None
    assert labels.chord_complexity(g7alt.to_chord(0), major) == 1 + 3 * 1.5
    assert labels.chord_complexity(Chord(8, Q.MAJ7), major) == 1 + 1.5  # bVImaj7
    assert labels.chord_complexity(Chord(1, Q.DIM7, bass=4), major) == 1 + 1.5 + 0.5 + 1


def test_loops_and_harmonic_rhythm() -> None:
    ii_v_i = [
        Chord(2, Q.MIN7, duration=16),
        Chord(7, Q.DOM7, duration=16),
        Chord(0, Q.MAJ7, duration=32),
    ]
    assert labels.loops([Chord(0, Q.MAJ), Chord(5, Q.MAJ), Chord(7, Q.DOM7)])  # V -> I
    assert not labels.loops([Chord(0, Q.MAJ), Chord(9, Q.MIN)])
    assert labels.harmonic_rhythm(ii_v_i) is HarmonicRhythm.MEDIUM
    assert labels.harmonic_rhythm([Chord(0, Q.MAJ, duration=4)] * 2) is HarmonicRhythm.FAST
    assert labels.harmonic_rhythm([Chord(0, Q.MAJ)]) is HarmonicRhythm.UNKNOWN


def test_complexity_buckets_are_ordered_and_all_used_despite_ties() -> None:
    scores = [0.0] * 500 + [0.5] * 100 + [1.0] * 150 + [2.0] * 150 + [3.0] * 100
    edges = labels.complexity_edges(scores)
    assert edges == sorted(edges)
    buckets = {labels.complexity_bucket(x, edges) for x in scores}
    assert buckets == {1, 2, 3, 4, 5}


@pytest.mark.parametrize(
    ("text", "flat_minus", "expected"),
    [("C", False, (0, Mode.MAJOR)), ("A:minor", False, (9, Mode.MINOR)),
     ("G:mix", False, (7, Mode.MIXOLYDIAN)), ("D:dor", False, (2, Mode.DORIAN)),
     ("Db-maj", False, (1, Mode.MAJOR)), ("E- major", True, (3, Mode.MAJOR)),
     ("C-", False, (0, Mode.MINOR)), ("F# minor", False, (6, Mode.MINOR)), ("N", False, None)],
)  # fmt: skip
def test_parse_key_text(text: str, flat_minus: bool, expected: tuple[int, Mode] | None) -> None:
    assert parse_key_text(text, flat_minus=flat_minus) == expected


def _p(*syms: str) -> list:  # type: ignore[type-arg]
    return [parse_chord(s) for s in syms]


def test_detect_unambiguous_keys() -> None:
    g = detect_key(_p("C", "F", "G7", "C", "Am", "Dm", "G7", "C"))
    assert (g.tonic, g.mode) == (0, Mode.MAJOR)
    g = detect_key(_p("Am", "Dm", "E7", "Am", "F", "Dm", "E7", "Am"))
    assert (g.tonic, g.mode) == (9, Mode.MINOR)
    g = detect_key(_p("Ebmaj7", "Fm7", "Bb7", "Ebmaj7", "Cm7", "Fm7", "Bb7", "Ebmaj7"))
    assert (g.tonic, g.mode) == (3, Mode.MAJOR)


def test_group_key_merges_title_variants_and_split_is_deterministic() -> None:
    a = RawSong("ireal-forum", "1", [], title="The Autumn Leaves (Les Feuilles Mortes)")
    b = RawSong("choco/real-book", "2", [], title="autumn leaves")
    assert group_key(a) == group_key(b) == "t:autumnleaves"
    assert split_of(group_key(a)) == split_of("t:autumnleaves")
    assert {split_of(f"t:{i}") for i in range(500)} == {"train", "valid", "test"}
