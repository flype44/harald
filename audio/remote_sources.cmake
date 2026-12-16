# SPDX-License-Identifier: MPL-2.0
#
# The remote control's portable sources (audio/remote.h): the one list that the audio service,
# the logic program and the native build all compile, so no tested code can differ from shipped
# code. It reads frames with the core's reader (core/reader.c), which is part of the list.

set(HARALD_REMOTE_SOURCES
    ${CMAKE_CURRENT_LIST_DIR}/remote.c
    ${CMAKE_CURRENT_LIST_DIR}/remote_avctp.c
    ${CMAKE_CURRENT_LIST_DIR}/remote_record.c
    ${CMAKE_CURRENT_LIST_DIR}/remote_target.c
    ${CMAKE_CURRENT_LIST_DIR}/remote_volume.c
    ${CMAKE_CURRENT_LIST_DIR}/remote_wire.c
    ${CMAKE_CURRENT_LIST_DIR}/../core/reader.c
)
