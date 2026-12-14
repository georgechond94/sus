from __future__ import annotations

from fractions import Fraction

from ml.data.ireal import _obfusc50, chart_chords, parse_url, unscramble


def _syms(music: str) -> list[tuple[str, float]]:
    chords, _ = chart_chords(music)
    return [(c.symbol, float(c.duration)) for c in chords]


def test_cells_give_beat_positions() -> None:
    assert _syms("[T44C^7 A-7 |D-7,G7,C^7,A7,]") == [
        ("C^7", 8), ("A-7", 8), ("D-7", 4), ("G7", 4), ("C^7", 4), ("A7", 4),
    ]  # fmt: skip


def test_whole_bar_and_sustain_over_empty_bar() -> None:
    assert _syms("T44C   |    |G7   Z") == [("C", 32), ("G7", 16)]


def test_three_four_time() -> None:
    chords, meter = chart_chords("T34C  |G7  |C  Z")
    assert meter == (3, 4)
    assert [float(c.duration) for c in chords] == [12, 12, 12]


def test_repeat_bar_signs() -> None:
    assert _syms("T44D-7 G7 | x |C^7   | r|   Z") == [
        ("D-7", 8), ("G7", 8), ("D-7", 8), ("G7", 8), ("C^7", 16), ("D-7", 8), ("G7", 8),
        ("C^7", 16),
    ]  # fmt: skip


def test_repeats_with_first_and_second_endings() -> None:
    music = "{T44C   |N1G7   }        |N2F   ]"
    assert [s for s, _ in _syms(music)] == ["C", "G7", "C", "F"]


def test_repeat_without_endings_plays_twice() -> None:
    assert [s for s, _ in _syms("{T44C   |G7   }F   Z")] == ["C", "G7", "C", "G7", "F"]


def test_markup_takes_no_cells_and_alternates_are_ignored() -> None:
    music = "*A[T44<Intro>sC^7(E-7) lA-7 |fD-7 YG7 QZ"
    assert _syms(music) == [("C^7", 8), ("A-7", 8), ("D-7", 8), ("G7", 8)]


def test_no_chord_and_slash_bass() -> None:
    assert _syms("T44n   |C/E   Z") == [("NC", 16), ("C/E", 16)]


def test_fractional_cells_stay_exact() -> None:
    chords, _ = chart_chords("T44C D E |")
    assert [c.duration for c in chords] == [Fraction(16, 3)] * 3


def test_unscramble_is_inverse_of_scramble() -> None:
    plain = "".join(chr(65 + (i * 7) % 26) for i in range(173))
    # Re-scramble the way iReal does: every full 50-char block except a short tail.
    blocks, rest = [], plain
    while len(rest) > 50:
        b, rest = rest[:50], rest[50:]
        blocks.append(b if len(rest) < 2 else _obfusc50(b))
    scrambled = "1r34LbKcu7" + "".join(blocks) + rest
    assert unscramble(scrambled) == plain


def test_parse_url_fields() -> None:
    music = "1r34LbKcu7" + "[T44C^7XyQ|G7XyQZ"
    url = "irealb://" + "My%20Song=Doe%20John==Medium%20Swing=C==" + music + "==120=0"
    (song,) = parse_url(url)
    assert (song.title, song.composer, song.style, song.key, song.bpm) == (
        "My Song", "Doe John", "Medium Swing", "C", 120,
    )  # fmt: skip
    assert _syms(song.music) == [("C^7", 16), ("G7", 16)]
