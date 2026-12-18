# Shared sensor drivers

- The drivers live in
  [walkthru-earth/embedded-sensor-codecs](https://github.com/walkthru-earth/embedded-sensor-codecs)
  (#17). `idf_component.yml` here pins its tag, and every board
  `dependencies.lock` records the commit. Bump the tag, rebuild every board so
  each lock moves, and update the `THIRD_PARTY_NOTICES.md` row in the same PR.
  `component-pins-test` and `tools/sensor_codecs_library.py` fail when the
  locks or the row disagree. Fix a driver bug in the library and release it
  there, never copy a driver back into this folder.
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
- The firmware keeps a fake-bus host test per driver under `tools/`, built
  against the locked commit with ASan and UBSan through a Pixi task listed in
  `tools/AGENTS.md`. The library runs the same cases in its own CI.
- Each shared part also has a plugin manifest at `modules/<id>/module.json`
  (#17), validated against `docs/shared/plugins/v0.1.0/`. It names the
  columns, units and semantics a board pulls in through `board.json`
  segments. The checked-in `<id>_module.h` beside it is generated. Never edit
  it by hand, change the manifest and run `pixi run plugin-headers`.
  `plugin-contract-test` and `sensor-module-test` fail on a stale header.
- A board-only part keeps its manifest under the board's own `modules/`
  folder, not here, and lists it in that board's `board.json`
  `local_modules`, or its segments fail as an unknown module. See
  `docs/shared/plugins/README.md`.
