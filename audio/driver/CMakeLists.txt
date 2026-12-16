# harald.audio: the AHI driver (DEVS:AHI) and its mode file (DEVS:AudioModes).

add_executable(harald_audio driver.c play.c)
target_compile_definitions(harald_audio PRIVATE
    __NOLIBBASE__
    LIBRARY_NAME="harald.audio"
    LIBRARY_IDSTRING="$VER: harald.audio ${PROJECT_VERSION_MAJOR}.${PROJECT_VERSION_MINOR} ${HARALD_DATE}"
)
target_compile_options(harald_audio PRIVATE ${HARALD_MODULE_COMPILE_OPTIONS})
target_link_options(harald_audio PRIVATE ${HARALD_MODULE_LINK_OPTIONS})
target_include_directories(harald_audio PRIVATE ${PROJECT_SOURCE_DIR})
target_link_libraries(harald_audio PRIVATE Emu68Common::common gcc)

# Layout contract (do-not-execute stub at offset 0, RT_ENDSKIP, no writable sections).
emu68_module_layout(harald_audio)

set_target_properties(harald_audio PROPERTIES
    OUTPUT_NAME harald
    SUFFIX ".audio"
)
install(TARGETS harald_audio RUNTIME DESTINATION DEVS/AHI)

# The mode file: written by modefile.py at build time.
find_package(Python3 REQUIRED COMPONENTS Interpreter)
set(HARALD_MODE_FILE ${CMAKE_CURRENT_BINARY_DIR}/HARALD)
add_custom_command(OUTPUT ${HARALD_MODE_FILE}
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/modefile.py ${HARALD_MODE_FILE}
    DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/modefile.py
    VERBATIM)
add_custom_target(harald_mode_file ALL DEPENDS ${HARALD_MODE_FILE})
install(FILES ${HARALD_MODE_FILE} DESTINATION DEVS/AudioModes)
