def test_steady_pass_takes_the_second_pass_and_chases_tied_notes() -> None:
    from ml.engine import steady_pass

    def ev(ppq: float, kind: str, note: int) -> dict[str, object]:
        return {"ppq": ppq, "type": kind, "channel": 0, "note": note, "value": 90}

    # Loop of 4 beats. Note 60 is pushed in at 3.5 and tied over the downbeat of each pass;
    # note 64 ends exactly on the downbeat (not sounding there); 67 plays inside pass 1.
    events = [
        ev(0.0, "on", 60), ev(1.0, "off", 60),
        ev(2.0, "on", 64), ev(4.0, "off", 64),
        ev(3.5, "on", 60), ev(4.5, "off", 60),
        ev(5.0, "on", 67), ev(6.0, "off", 67),
        ev(7.5, "on", 60), ev(8.5, "off", 60),
    ]  # fmt: skip
    out = steady_pass(events, 4.0)
    first = [e for e in out if e.get("first")]
    assert [(e["ppq"], e["note"]) for e in first] == [(0.0, 60)]
    rest = [(e["ppq"], e["type"], e["note"]) for e in out if not e.get("first")]
    assert rest == [
        (0.0, "off", 64), (0.5, "off", 60), (1.0, "on", 67), (2.0, "off", 67), (3.5, "on", 60)
    ]  # fmt: skip
