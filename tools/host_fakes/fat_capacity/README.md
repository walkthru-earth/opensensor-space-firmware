# FAT capacity host fakes

`pixi run flash-volume-test` also compiles the real
`firmware/common/src/fat_capacity.h` against these two headers and runs
`tools/test_fat_capacity.cpp`. The fake `esp_vfs_fat_info` returns a scripted
result, total and free, and records the mount path it was given. The test
covers a failed query, free above total, an empty volume (free equals total)
and a normal one. It does not touch a real card or the internal flash volume.
