# Harald's command (C:Harald): a hosted program, a client of harald.library like any other.
# One program with a command a word: harald start, harald list, harald pair ... (harald.c).

add_executable(harald_command harald.c start.c list.c pair.c services.c gatt.c trace.c common.c
    ${PROJECT_SOURCE_DIR}/core/sdp_data.c ${PROJECT_SOURCE_DIR}/core/reader.c)
set_target_properties(harald_command PROPERTIES OUTPUT_NAME Harald)
target_compile_definitions(harald_command PRIVATE
    TOOL_VERSION="${PROJECT_VERSION_MAJOR}.${PROJECT_VERSION_MINOR} ${HARALD_DATE}")
target_compile_options(harald_command PRIVATE -O2 ${HARALD_WARNINGS})
target_link_options(harald_command PRIVATE -s)
# services.c reads a device's answer with the core's data element reader.
target_include_directories(harald_command PRIVATE ${PROJECT_SOURCE_DIR}
    $<TARGET_PROPERTY:Emu68Common::common,INTERFACE_INCLUDE_DIRECTORIES>)
target_link_libraries(harald_command PRIVATE harald_headers)
install(TARGETS harald_command RUNTIME DESTINATION C)
