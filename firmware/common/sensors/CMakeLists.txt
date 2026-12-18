# The drivers and frame parsers come from walkthru-earth/embedded-sensor-codecs
# (idf_component.yml). This component keeps only the generated module headers
# in modules/, so it compiles nothing itself.
idf_component_register(
    INCLUDE_DIRS "modules")
os_pin_cxx_standard(${COMPONENT_LIB})
os_map_source_paths(${COMPONENT_LIB})
