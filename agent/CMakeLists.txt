# The pairing requester: a hosted program, a client of harald.library, that puts the stack's
# pairing questions to the user. Intuition and GadTools only, so that pairing works without MUI.

add_executable(HaraldAgent main.c requester.c ${PROJECT_SOURCE_DIR}/tools/words.c)
target_compile_definitions(HaraldAgent PRIVATE
    TOOL_VERSION="${PROJECT_VERSION_MAJOR}.${PROJECT_VERSION_MINOR} ${HARALD_DATE}")
target_compile_options(HaraldAgent PRIVATE -O2 ${HARALD_WARNINGS})
target_link_options(HaraldAgent PRIVATE -s)
target_include_directories(HaraldAgent PRIVATE ${PROJECT_SOURCE_DIR})
target_link_libraries(HaraldAgent PRIVATE harald_headers)
install(TARGETS HaraldAgent RUNTIME DESTINATION DEVS/Harald/Services)
