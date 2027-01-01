# Changes since v0.2.0

What is on `main` and in no release yet, for the notes of the next one. Nothing
here is published. Empty this page when its text goes into
[release-notes.md](release-notes.md), see
[Cutting a release](development.md#cutting-a-release).

**The next version should be v0.3.0 and not v0.2.1.** The boards do something new
with an answer of the store, and page 11 has a new key. v0.2.1 would say that only
errors were mended.

| Board | Firmware |
| --- | --- |
| M5Stack CoreS3 | v6.51 |
| Waveshare ESP32-S3-SIM7670G-4G V2 | v2.45 |
| Waveshare ESP32-S3-ePaper-3.97 | v0.21 |
| ELECROW CrowPanel 4.2" E-paper | v0.21 |

## New

- **A store can ask for files later.** The place of Walkthru.Earth will take the
  files of a moving sensor one day late. The board now waits for that day without
  an error, and everything older still goes up. Before, it tried the same file
  again and again, and the description of the sensor was no longer updated.
  Boards at another store work as before. See
  [Files that come too early](ble-sync-protocol.md#files-that-come-too-early).
- The app can show until when the files wait, once it knows the new key
  `wait_until`, see the [migration notes](mobile-migration.md).

## Mended

- **A CoreS3 without a battery no longer reports a battery at 0 percent.**
  `battery_percent` is now empty when there is no battery voltage, like
  `battery_mv`. Files that are written already keep the 0.
- **Auto rotation of the ePaper-3.97 is right in landscape.** The picture was upside
  down in both landscape positions, and right in both portrait ones. Every version
  with Auto since 2026-11-21 has this fault, also v0.1.0 and v0.2.0. A fixed setting
  of 0, 90, 180 or 270 stays as it is. If you chose one only because Auto was wrong,
  you can go back to Auto. See
  [Which way up](../boards/waveshare-esp32-s3-epaper-397/README.md#which-way-up).
- When a store took everything but the description of the sensor
  (`collection.json`), the board tried again every 30 seconds for as long as that
  lasted. Now it waits longer each time, up to one hour. New data files do not
  wait for that, they still go up at once.
- When the answer of the store to a file was lost and an older file came back to the
  card before the next try, the board took the first file for another one. It then never
  sent the description of that file (`data_HHMM.json`). Now it sends the file without
  an answer first. This does not repair files that are in this state already. Their
  rows are safe in the store and on the card, but the description is still missing in
  the store.

## Not tested

No board has run this yet. Everything was tried on a computer only.
