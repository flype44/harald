# SPDX-License-Identifier: MPL-2.0
#
# The hands-free service's portable sources: the lists that the service, the logic program
# and the native build all compile, so no tested code can differ from shipped code.

# The RFCOMM multiplexer (hfp/rfcomm.h). It reads frames with the core's reader.
set(HARALD_RFCOMM_SOURCES
    ${CMAKE_CURRENT_LIST_DIR}/rfcomm.c
    ${CMAKE_CURRENT_LIST_DIR}/rfcomm_control.c
    ${CMAKE_CURRENT_LIST_DIR}/rfcomm_frame.c
    ${CMAKE_CURRENT_LIST_DIR}/rfcomm_link.c
    ${CMAKE_CURRENT_LIST_DIR}/../core/reader.c
)

# The Audio Gateway (hfp/ag.h). It reads service records with the core's reader.
set(HARALD_AG_SOURCES
    ${CMAKE_CURRENT_LIST_DIR}/ag.c
    ${CMAKE_CURRENT_LIST_DIR}/ag_line.c
    ${CMAKE_CURRENT_LIST_DIR}/ag_record.c
    ${CMAKE_CURRENT_LIST_DIR}/../core/reader.c
    ${CMAKE_CURRENT_LIST_DIR}/../core/sdp_data.c
)
