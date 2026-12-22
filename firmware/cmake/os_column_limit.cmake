# The column limit of one board image.
#
# telemetry::kMaxColumns (firmware/common/src/parquet_writer.h) sizes the row
# queue in internal RAM and the writer block in PSRAM. Without this call an
# image pays for the 128 columns the writer accepts at most. A board project
# calls os_set_column_limit() with its telemetry_fields.inc after including
# project.cmake and before project(). It counts the FIELD rows and rounds up
# to 8, so nobody keeps a number by hand and a new sensor needs no edit.
#
# The definition goes to every component, because a type sized by it must have
# one size in the whole image. tools/check_idf_target.py fails a telemetry
# build that misses it or has another number.
include_guard(GLOBAL)

# The most columns the writer accepts, telemetry::kColumnCeiling.
# `pixi run plugin-contract` checks that the two agree.
set(OS_COLUMN_CEILING 128)

function(os_column_limit fields_inc result)
    file(STRINGS "${fields_inc}" rows REGEX "^FIELD\\(")
    list(LENGTH rows count)
    if(count EQUAL 0)
        message(FATAL_ERROR "os_column_limit: no FIELD row in ${fields_inc}")
    endif()
    if(count GREATER OS_COLUMN_CEILING)
        message(FATAL_ERROR
            "os_column_limit: ${fields_inc} has ${count} columns, the writer accepts "
            "${OS_COLUMN_CEILING}. Remove columns. To raise the limit, see "
            "docs/shared/board-porting.md, Room for more sensors.")
    endif()
    math(EXPR limit "(${count} + 7) / 8 * 8")
    set(${result} ${limit} PARENT_SCOPE)
endfunction()

function(os_set_column_limit fields_inc)
    os_column_limit("${fields_inc}" limit)
    idf_build_set_property(COMPILE_DEFINITIONS "OS_MAX_COLUMNS=${limit}" APPEND)
    # A new FIELD row configures again.
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${fields_inc}")
    message(STATUS "os_column_limit: ${limit} columns")
endfunction()
