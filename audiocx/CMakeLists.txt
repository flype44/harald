# SPDX-License-Identifier: MPL-2.0
#
# HaraldAudioCX (SYS:Tools/HaraldAudioCX): a commodity with a small MUI window, a client
# of the audio service's port. It needs the MUI SDK's headers, Lamp.mcc's among them; without them it
# is left out and the rest still builds.

include(${CMAKE_CURRENT_SOURCE_DIR}/sources.cmake)

if(NOT HARALD_MUI_SDK OR NOT EXISTS "${HARALD_MUI_SDK}/libraries/mui.h"
   OR NOT EXISTS "${HARALD_MUI_SDK}/mui/Lamp_mcc.h")
    message(NOTICE "Harald: no MUI SDK with Lamp.mcc (HARALD_MUI_SDK=${HARALD_MUI_SDK}): HaraldAudioCX is NOT built")
    return()
endif()

add_executable(HaraldAudioCX main.c gui.c glyph.c icon.c ${HARALD_PLAYERS_SOURCES} ${PROJECT_SOURCE_DIR}/audio/control.c
    view.c ${PROJECT_SOURCE_DIR}/tools/common.c ${PROJECT_SOURCE_DIR}/tools/words.c)
target_compile_definitions(HaraldAudioCX PRIVATE
    TOOL_VERSION="${PROJECT_VERSION_MAJOR}.${PROJECT_VERSION_MINOR} ${HARALD_DATE}")
target_compile_options(HaraldAudioCX PRIVATE -O2 ${HARALD_WARNINGS})
target_link_options(HaraldAudioCX PRIVATE -s)
target_include_directories(HaraldAudioCX PRIVATE ${PROJECT_SOURCE_DIR})
# The SDK's headers are not ours to warn about.
target_include_directories(HaraldAudioCX SYSTEM PRIVATE ${HARALD_MUI_SDK})
# amiga.lib: DoMethod(), HookEntry(), the commodity macros' functions and ArgArrayInit().
target_link_libraries(HaraldAudioCX PRIVATE harald_headers amiga)
install(TARGETS HaraldAudioCX RUNTIME DESTINATION Tools)
# The icon is a static asset, made by dist/icons/make_icons.py when the art changes.
install(FILES ${PROJECT_SOURCE_DIR}/dist/HaraldAudioCX.info DESTINATION Tools)
