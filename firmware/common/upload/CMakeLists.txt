idf_component_register(
    SRCS "src/os_upload_sigv4.cpp" "src/os_upload_sts.cpp" "src/os_upload_policy.cpp" "src/os_upload_target.cpp" "src/os_upload_request.cpp" "src/os_upload_ledger.cpp" "src/os_upload_extent.cpp" "src/os_upload_status.cpp" "src/os_upload_sent.cpp" "src/os_upload_engine.cpp" "src/os_upload_planner.cpp" "src/os_upload_config.cpp" "src/os_upload_lifecycle.cpp" "src/os_upload_device.cpp" "src/os_upload_task.cpp"
    INCLUDE_DIRS "src"
    REQUIRES common
    PRIV_REQUIRES esp_http_client esp-tls mbedtls esp_timer heap)
os_pin_cxx_standard(${COMPONENT_LIB})
os_map_source_paths(${COMPONENT_LIB})
