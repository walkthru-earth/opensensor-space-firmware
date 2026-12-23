# Decision records

Short records of design choices that span firmware, the uploader, the mobile
app or the STAC spec. Each one names the options, the choice, who owns which
part and what would reopen it. Code and contracts are the truth. A record says
why they look the way they do.

A record is Proposed until the owner signs it off on its issue, then Accepted.
A later record can supersede an earlier one, and the old one stays as history.

| Record | Issue | Status |
| --- | --- | --- |
| [0001 Who writes STAC for a standalone Wi-Fi Thing](0001-standalone-thing-stac.md) | [#109](https://github.com/walkthru-earth/opensensor-space-firmware/issues/109) | Accepted 2026-11-04, the board writes STAC (OD-2026-11-04-D) |
| [0002 Small Parquet files, compaction and range reads](0002-small-parquet-files.md) | [#25](https://github.com/walkthru-earth/opensensor-space-firmware/issues/25) | Proposed, pending owner sign off |
| [0003 Metadata-driven apps](0003-metadata-driven-apps.md) | [#17](https://github.com/walkthru-earth/opensensor-space-firmware/issues/17), mobile [#219](https://github.com/walkthru-earth/opensensor-space-mobile/issues/219) | Decided 2026-11-17 by the owner, firmware side built |
| [0004 Internal flash archive when the card is missing](0004-flash-fallback-archive.md) | Owner request 2026-11-21 | Accepted 2026-11-21 by the owner, built |
| [0005 Record only with a real time and after setup](0005-record-only-with-time-and-setup.md) | Owner request 2026-12-15 | Accepted 2026-12-15 by the owner, built |
| [0006 Upload to any object storage](0006-upload-to-any-object-storage.md) | [#81](https://github.com/walkthru-earth/opensensor-space-firmware/issues/81), [#144](https://github.com/walkthru-earth/opensensor-space-firmware/issues/144), [#261](https://github.com/walkthru-earth/opensensor-space-firmware/issues/261) | Accepted 2026-12-17 by the owner, built, bench evidence on CoreS3 and ePaper-3.97 with source.coop only |
| [0007 Predictable file names](0007-predictable-names-and-day-index.md) | [#145](https://github.com/walkthru-earth/opensensor-space-firmware/issues/145) | Accepted 2026-12-22 by the owner, built, bench tests open except one, see [the state](0007-predictable-names-and-day-index.md#bench-state-on-2026-12-23). Files are `data_HHMM`, then `data_HHMM_02`, with no day index |
| [0008 Store only what is necessary](0008-lean-columns.md) | Owner request 2026-12-22 | Accepted 2026-12-22, built, bench tests open, some in part, see [the state](0008-lean-columns.md#bench-state-on-2026-12-23). Fewer columns, the same names and `field_id` values on every board |

## Writing a record

- Name it `NNNN-short-slug.md` with the next free number.
- Open with a small table of status, date, issue and the sources it rests on.
- Cite code and docs by repo path and spec text by full commit. Use numbers
  only from the repo, its bench records or the issue threads.
- Add a row to the table above and link the record from the pages it affects.
- Decisions that touch the mobile app or stac-opensensor go in the durable
  ecosystem register,
  [stac-opensensor `docs/decisions.md`](https://github.com/walkthru-earth/stac-opensensor/blob/83787768cc8451109d48a03d4ef5493ffcd403dd/docs/decisions.md).
