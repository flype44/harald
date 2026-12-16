# The Prefs program (SYS:Prefs/Harald): a hosted MUI program, a client of harald.library.
# It needs the MUI SDK's headers; without them it is left out and the rest still builds.

if(NOT HARALD_MUI_SDK OR NOT EXISTS "${HARALD_MUI_SDK}/libraries/mui.h")
    message(NOTICE "Harald: no MUI SDK (HARALD_MUI_SDK=${HARALD_MUI_SDK}): the Prefs program is NOT built")
    return()
endif()

# The program's name is Harald; the target's cannot be, next to the project's.
add_executable(HaraldPrefs main.c gui.c listing.c ${PROJECT_SOURCE_DIR}/audio/control.c
    ${PROJECT_SOURCE_DIR}/tools/common.c ${PROJECT_SOURCE_DIR}/tools/words.c)
set_target_properties(HaraldPrefs PROPERTIES OUTPUT_NAME Harald)
target_compile_definitions(HaraldPrefs PRIVATE
    TOOL_VERSION="${PROJECT_VERSION_MAJOR}.${PROJECT_VERSION_MINOR} ${HARALD_DATE}")
target_compile_options(HaraldPrefs PRIVATE -O2 ${HARALD_WARNINGS})
target_link_options(HaraldPrefs PRIVATE -s)
target_include_directories(HaraldPrefs PRIVATE ${PROJECT_SOURCE_DIR})
# The SDK's headers are not ours to warn about.
target_include_directories(HaraldPrefs SYSTEM PRIVATE ${HARALD_MUI_SDK})
# amiga.lib: DoMethod() and HookEntry().
target_link_libraries(HaraldPrefs PRIVATE harald_headers amiga)
install(TARGETS HaraldPrefs RUNTIME DESTINATION Prefs)

# Workbench icon (a committed static asset; dist/icons/README.md says how it is made).
install(FILES ${PROJECT_SOURCE_DIR}/dist/Harald.info DESTINATION Prefs)
