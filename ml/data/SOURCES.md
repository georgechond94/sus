# Data sources

Verified 2026-12-12. Use is **personal** (decision 2), so non-commercial and research licences are
acceptable. Each source has its own adapter in `ml/data/sources/`, so the model can be retrained
on a commercially cleared subset if this ever becomes a product (sources marked ✗ for commercial
use would have to be dropped).

Raw downloads live in `data/raw/` (git-ignored). `make data` downloads them and checks their
hashes.

| Source | Location | Size | Licence | Commercial | Timing | Keys | Used |
| --- | --- | --- | --- | --- | --- | --- | --- |
| **iReal Pro charts** (forum posts + curated playlists, including the jazz-1350 set) | Raw `irealb://` URLs inside the ChoCo v1.0.0 zip (`partitions/ireal-pro/raw/`) | 8,371 forum files, ~118k charts before de-dup; playlists: jazz 1,401, pop 404, Brazilian 151, blues 55, country 51, Latin 51 | User-contributed charts, redistributed by ChoCo under CC BY 4.0 | ? (user content) | bars and beats | yes, annotated | ✓ parsed from raw iReal notation by our own parser (ChoCo's converted chords are lossy) |
| **Hooktheory / TheoryTab** (SheetSage release) | `github.com/chrisdonahue/sheetsage-data/raw/refs/heads/main/hooktheory/Hooktheory.json.gz`, sha256 `917b7cd5…8e0c` | 26,175 annotations, 20 MB | CC BY-NC-SA 3.0 | ✗ | beats | yes, annotated (incl. modes) | ✓ |
| **Chordonomicon v2** | `huggingface.co/datasets/ailsntua/Chordonomicon` → `chordonomicon_v2.csv`, sha256 `9d2f4ccd…9a8d` | 679,807 songs, 264 MB | CC BY-NC 4.0 (dataset card; the paper says MIT, and the card governs) | ✗ | none | no (key detection) | ✓ |
| **ChoCo v1.0.0**, audio partitions: Billboard (890), Isophonics (225), RWC-Pop (100), USpop2002 (195), Robbie Williams (62), JAAH (89, jazz), Chordify (50 × 4 annotators, one used), Schubert Winterreise | Zenodo record 7706751 → `choco-v1.0.0.zip` (467 MB) | see counts | CC BY 4.0; JAAH and Chordify CC BY-NC-SA 4.0 | mostly ✓ | seconds (beats where present) | mostly annotated | ✓ native Harte |
| **ChoCo**, score/leadsheet partitions: Real Book (2,846, jazz), Wikifonia (6,114), Band-in-a-Box (4,990), Weimar Jazz DB (456), Jazz Corpus (76), Nottingham (1,002, folk), Rock Corpus (200, Roman), When in Rome (449, classical, Roman), Mozart sonatas (54, Roman) | same zip | see counts | CC BY 4.0; Weimar ODbL; Mozart CC BY-NC-SA 4.0 | mostly ✓ | beats | annotated | ✓ parsed from the original notation (ChoCo's Harte conversion mislabels e.g. `D/f+` and `D%7`) |
| McGill Billboard (direct) | ddmal.music.mcgill.ca | 890 | CC0 | ✓ | | | covered by ChoCo |
| Weimar Jazz Database (direct) | jazzomat.hfm-weimar.de | 456 | ODbL | ✓ | | | covered by ChoCo |
| Jazz Harmony Treebank, mikeoliphant/JazzStandards | GitHub | ~150 / ~1,300 | various | | | | ✗ subsets of the iReal data already used |
| Hooktheory API (full TheoryTab) | hooktheory.com | — | needs an account and API agreement | ✗ | | | ✗ skipped (decision 3: no gated sources); the SheetSage release above covers 26k songs |

## Quality weighting

Clean, expert or curated sources (Hooktheory, Billboard, the Real Book, the iReal playlists,
Weimar, JAAH, the Rock Corpus) are up-weighted at training time relative to the user-scraped bulk
(Chordonomicon, iReal forum posts), as the spec's risk table asks. The weights are set in the
training config, not by duplicating data.

## Splits

Songs are split by a normalised title+artist group key across *all* sources, so the same song
from two corpora never lands in two splits.
