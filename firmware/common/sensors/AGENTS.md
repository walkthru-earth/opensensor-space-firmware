# Shared sensor drivers

- The drivers live in
  [walkthru-earth/embedded-sensor-codecs](https://github.com/walkthru-earth/embedded-sensor-codecs)
  (#17). `idf_component.yml` here pins its tag, or a full commit before the
  release, and every board `dependencies.lock` records the commit. To bump it,
  change it here, delete the `walkthru-earth/embedded-sensor-codecs` entry from
  every board `dependencies.lock` and build every board, because the component
  manager keeps a locked commit after the ref changes. For a full commit it
  writes that commit. For an annotated tag such as v1.2.0 the manager writes the
  tag object, not the commit, so set each lock `version` to the tag's commit
  (`git ls-remote <url> refs/tags/<tag>^{}`) and keep the `component_hash` it
  wrote. Update the `THIRD_PARTY_NOTICES.md` row in the same PR.
  `component-pins-test` and `tools/sensor_codecs_library.py` fail when the locks
  or the row disagree. Fix a driver bug in the library and release it there,
  never copy a driver back into this folder.
- With an annotated tag each configure then prints a NOTE that the codecs
  dependency has a new version, the tag object, and suggests
  `idf.py update-dependencies`. Do not run it. It rewrites the lock to the tag
  object, and `component-pins-test` and the host tests then fail because the
  lock no longer names the commit. A pin of a full commit prints no NOTE.
- Include the headers as `<embedded_sensor_codecs/...>` and name the types in
  full, `embedded_sensor_codecs::Sen6x` and
  `embedded_sensor_codecs::plantower::Parser`. `os_sensor_module.h` re-exports
  the module contract names (`Slot`, `resolve`, `init_error` and the rest) into
  `ossensor`, so the generated `<id>_module.h` headers keep their spelling.
- Drivers are bus agnostic and borrow `*Io` callbacks (`context`, `read`,
  optional `write` and timing) that take `std::span`. They never create or
  configure an I2C/UART controller, take a bus lock or allocate heap memory.
- Return raw words plus explicit validity flags. Board policy such as battery
  presence, warm-up, staleness, sample cadence and field mapping stays in the
  board trial. No board names or pins in the library or here.
- No board calls `Sen6x::identify()`. On 2026-12-21 a real SEN63C, sensor
  firmware 5.2, answered Get Product Type (0xD002) with `00085700`. Codecs 1.2.0
  took only `0x00085700`, the pinned 1.3.0 take both. The boards read Get
  Product Name (0xD014) instead. `identify()` leaves `product_name` empty once
  the type names the variant, so a board that moves to it must still call
  `product_name()`. On the CrowPanel and the ePaper-3.97 that text is the sensor
  model in the footer, and without it the footer lists no sensor. The SIM7670G
  only checks the name and writes the constant `kSen6xModel`.
- No board calls the SHT heater or the scan planner either. With a sensor that
  leaves out the `0x`, their results changed in 1.3.0 too. `assume_variant()` did
  not change, but it sets a variant, and the driver then refuses commands that
  the variant does not list. No board calls it. `sen6x-test` fails when a board
  starts to call one of these. Evidence is in the ePaper-3.97 bench record (#292).
- The firmware keeps a fake-bus host test per driver under `tools/`, built
  against the locked commit with ASan and UBSan through a Pixi task listed in
  `tools/AGENTS.md`. The library runs the same cases in its own CI.
- Each shared part also has a plugin manifest at `modules/<id>/module.json`
  (#17), validated against `docs/shared/plugins/v0.1.0/`. It names the
  columns, units and semantics a board pulls in through `board.json`
  segments. The checked-in `<id>_module.h` beside it is generated. Never edit
  it by hand, change the manifest and run `pixi run plugin-headers`.
  `plugin-contract-test` and `sensor-module-test` fail on a stale header.
- Shared manifests are `pmsa003`, `pms5003t`, `ltr553`, `max17048`,
  `battery_health`, `sen63c` and `sps30`. The SPS30 driver is
  `embedded_sensor_codecs/sps30.h` (codecs 1.2.0 and later). The
  Waveshare V2 is the first board with an SPS30, and has the SEN63C with both
  segments (#292).
- A board that ships only some segments of a module, such as the CrowPanel
  and ePaper-3.97 with `sen63c` `core` but not `numbers`, resolves its slots
  with the segment form `ossensor::resolve(kColumns, kColumnSegments,
  std::array{Segment::core}, kFields)`. The other columns map to `kNoSlot`
  and write nothing. The two argument form needs every module column on the
  board and fails to compile otherwise.
- A board may rename a module column with a segment `overrides` entry in
  `board.json`, never on a `system` segment. The generated header keeps the
  module name, and `ossensor::resolve` without a rename list matches by name
  only, so a clashing column would silently resolve to the other module's
  slot. A board that renames passes the codecs `Rename` list
  (`embedded_sensor_codecs/module.h`) to the resolve overload that takes it in
  its `sensor_modules.h`, and asserts `slots_disjoint` over all its modules.
  The Waveshare V2 does both for the SEN63C climate (#292). `sensor-module-test`
  resolves every board with the renames of its `board.json`, checks that no two
  modules share a slot and that the Waveshare list equals `board.json`. See
  `docs/shared/plugins/README.md#segment-overrides`.
- A board-only part keeps its manifest under the board's own `modules/`
  folder, not here, and lists it in that board's `board.json`
  `local_modules`, or its segments fail as an unknown module. See
  `docs/shared/plugins/README.md`.
