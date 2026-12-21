# SPDX-License-Identifier: MPL-2.0
#
# The hands-free service, a proof of concept: a hosted program, a client of harald.library, around
# the RFCOMM multiplexer and the Audio Gateway (hfp/sources.cmake). Built, not installed: it is
# run by hand.

include(${CMAKE_CURRENT_SOURCE_DIR}/sources.cmake)

set(HARALD_HFP_SERVICE_SOURCES ${HARALD_RFCOMM_SOURCES} ${HARALD_AG_SOURCES})
list(REMOVE_DUPLICATES HARALD_HFP_SERVICE_SOURCES)

add_executable(HaraldHFP main.c ${HARALD_HFP_SERVICE_SOURCES})
target_compile_definitions(HaraldHFP PRIVATE
    TOOL_VERSION="${PROJECT_VERSION_MAJOR}.${PROJECT_VERSION_MINOR} ${HARALD_DATE}")
target_compile_options(HaraldHFP PRIVATE -O2 ${HARALD_WARNINGS})
target_link_options(HaraldHFP PRIVATE -s)
target_include_directories(HaraldHFP PRIVATE ${PROJECT_SOURCE_DIR}
    $<TARGET_PROPERTY:Emu68Common::common,INTERFACE_INCLUDE_DIRECTORIES>)
target_link_libraries(HaraldHFP PRIVATE harald_headers)
