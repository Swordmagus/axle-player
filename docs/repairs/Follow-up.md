# Additional desktop and interrupted-save checks

13 December 2026 · Windows x64 · [Build identifiers and original findings](2026-12-13.md)

These tests used the same player and bridge as the repair preview. No binaries or settings changed after the earlier tests.

## Floating playback and menus

Both engines stayed paused in a restored, non-minimized window while a different process held focus. There were no foreground interruptions. On return, the recorded Play glyph and position matched. Physical Play and Pause repainted the button. Both skip commands repainted the elapsed time. All six headings opened and dismissed with measured pixel differences. The seek thumb and decoded picture moved during a held drag. Back returned to a usable library. The 125-second run cannot rule out an hour-long freeze or display sleep and wake failures.

| Test | Engine | Outcome | Passed checks | Seconds in background | Menu samples | Journal heartbeats | Longest heartbeat interval, ms |
|---|---|---|---:|---:|---:|---:|---:|
| awake-paused | vlc | Pass | 12 | 125.94 | 6 | 13 | 10015 |
| awake-paused | mpc-native | Pass | 12 | 125.0 | 6 | 13 | 10012 |
| review-reports | vlc | Pass | 3 | – | – | 2 | 10006 |
| review-reports | mpc-native | Pass | 3 | – | – | 2 | 10009 |
| review-caption | vlc | Pass | 6 | – | – | – | – |
| review-caption | mpc-native | Pass | 6 | – | – | – | – |
| review-flyouts | vlc | Invalid fixture | 2 | – | – | – | – |
| review-flyouts | mpc-native | Invalid fixture | 2 | – | – | – | – |
| tracks-physical | vlc | Pass | 6 | – | – | – | – |
| tracks-physical | mpc-native | Pass | 6 | – | – | – | – |
| tracks-uia | vlc | Pass | 6 | – | – | – | – |
| tracks-uia | mpc-native | Pass | 6 | – | – | – | – |

Heartbeat counts cover the complete session. The report-panel tests deliberately provoke a worker launch failure or a rejected media file in a disposable profile. They check the View and Settings entry points, keyboard dismissal, native evidence and periodic records. The journal can record observed errors and stalls. It cannot identify all possible defects or infer a unique cause from every symptom.

## P09 recovery under interruption

A test child began publishing 9,900 queue entries to a disposable profile. The driver terminated that child after the temporary file appeared. The original SHA-256 stayed identical. A held reader prevented the next write and retained its old bytes. The next edit succeeded after the reader closed. The history opt-out and configured folder survived.

A 3 MiB temporary file remained after forced termination. Its presence is part of the evidence. Define safe orphan ownership and cleanup before making any automatic removal policy. Cross-version writers still need explicit compatibility review. P09 remains partial.

## Transport menu fixtures

The first flyout attempt used the single-audio captions fixture. That file lacks the three required audio names and 80 subtitle choices. Both rejected runs are retained. The tracks tests use the intended multi-track fixture. The separate caption tests open every heading, maximize and restore using the caption button, then check physical Play and Pause against the clock.
