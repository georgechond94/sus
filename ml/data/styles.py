"""Map source genre/style text onto the ~10 style tokens (spec "Auto-labels").

Rules are ordered keyword matches; the first hit wins. Classical, film and soundtrack music
map to 'cinematic' (lush, chromatic harmony is what users of that token want); country and
bluegrass map to 'folk'; rap/hip-hop to 'soulrnb'. See ADR 0005.
"""

from __future__ import annotations

import re

from ml.core.controls import Style

S = Style
_RULES: list[tuple[str, Style]] = [
    (
        r"gospel|worship|christian|christelijk|hymn|church|praise|ccm|rosary|vbs|sunday school",
        S.GOSPEL,
    ),
    (
        r"bossa|samba|choro|latin|salsa|mambo|cha.?cha|bolero|tango|rumba|cumbia|reggaeton|"
        r"brazil|mpb|baião|baiao|frevo|son\b|afro.?cuban|bachata|merengue|flamenco|mexican|"
        r"ranchera|forr[oó]|axé|tropical|vallenato|sertanejo|norte[nñ]o|banda\b",
        S.LATIN,
    ),
    (r"blues|shuffle", S.BLUES),
    (
        r"soul|r.?n.?b|rnb|r&b|funk|motown|disco|neo.?soul|hip.?hop|rap|trap|urban|"
        r"new jack|quiet storm",
        S.SOULRNB,
    ),
    (
        r"swing|bebop|bop\b|jazz|ballad even|bebop|standard|up tempo|medium up|"
        r"waltz|gypsy|manouche|dixieland|big band|fusion",
        S.JAZZ,
    ),
    (
        r"film|movie|soundtrack|score|cinematic|classical|orchestral|baroque|romantic era|"
        r"opera|musical|broadway|show tune|anime|otacore|video game|game",
        S.CINEMATIC,
    ),
    (
        r"house|techno|trance|edm|electro|dubstep|drum and bass|dnb|synth|dance|garage|"
        r"ambient|chill|lo.?fi|idm|downtempo",
        S.ELECTRONIC,
    ),
    (
        r"folk|country|bluegrass|celtic|irish|fiddle|americana|singer.?songwriter|"
        r"acoustic|traditional|old.?time|nashville|stomp and holler|honky",
        S.FOLK,
    ),
    (
        r"rock|metal|punk|grunge|alternative|indie|emo|hardcore|garage rock|britpop|"
        r"new wave|shoegaze|british invasion|nwobhm|jam band|c86|psych|surf|mod revival",
        S.ROCK,
    ),
    (
        r"pop|k.?pop|j.?pop|ballad|adult contemporary|easy listening|cabaret|chanson|"
        r"schlager|holiday|christmas|opm|boy band|girl group|idol|neo mellow|talent show|alt z|"
        r"pixie|bubblegum|teen",
        S.POP,
    ),
]
_COMPILED = [(re.compile(p, re.IGNORECASE), s) for p, s in _RULES]


def style_from_text(*texts: str | None, default: Style = Style.OTHER) -> Style:
    """First matching rule over the given texts, most specific text first."""
    for text in texts:
        if not text:
            continue
        for rx, style in _COMPILED:
            if rx.search(text):
                return style
    return default
