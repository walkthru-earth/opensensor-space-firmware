# STAC File Item builder (#142), Thing Collection builder (#145) and the
# Collection README.md and AGENTS.md renderer (#144). Board neutral. The Item
# is opt in through oslogger::Config. The logger uploader renders the
# Collection, README.md and AGENTS.md (#144).
idf_component_register(
    SRCS "src/os_stac_item.cpp" "src/os_stac_collection.cpp"
         "src/os_stac_markdown.cpp"
    INCLUDE_DIRS "src"
    REQUIRES common location)
os_pin_cxx_standard(${COMPONENT_LIB})
os_map_source_paths(${COMPONENT_LIB})
# round2() and the statistics sums must round each operation as JavaScript
# does. Xtensa has no double FMA today, but never let the compiler fuse one.
target_compile_options(${COMPONENT_LIB} PRIVATE -ffp-contract=off)
