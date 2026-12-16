# The HID service: a hosted program, a client of harald.library, around the portable host
# (hid/sources.cmake) and the report-descriptor parser (external/hid-parser).

include(${CMAKE_CURRENT_SOURCE_DIR}/sources.cmake)
include(${PROJECT_SOURCE_DIR}/external/hid-parser/sources.cmake)

add_executable(HaraldHID main.c ${HARALD_HID_SOURCES} ${HID_PARSER_SOURCES})
target_compile_definitions(HaraldHID PRIVATE
    TOOL_VERSION="${PROJECT_VERSION_MAJOR}.${PROJECT_VERSION_MINOR} ${HARALD_DATE}")
target_compile_options(HaraldHID PRIVATE -O2 ${HARALD_WARNINGS})
target_link_options(HaraldHID PRIVATE -s)
target_include_directories(HaraldHID PRIVATE ${PROJECT_SOURCE_DIR} ${HID_PARSER_INCLUDE}
    $<TARGET_PROPERTY:Emu68Common::common,INTERFACE_INCLUDE_DIRECTORIES>)
target_link_libraries(HaraldHID PRIVATE harald_headers)
install(TARGETS HaraldHID RUNTIME DESTINATION DEVS/Harald/Services)
