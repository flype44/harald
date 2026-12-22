# SPDX-License-Identifier: MPL-2.0
#
# The audio service's portable sources: the lists that the audio service, the logic
# programs and the native build all compile, so no tested code can differ from shipped
# code. Each list has one owner file set; add a file to the list it belongs to.

# The SBC encoder (audio/sbc.h).
set(HARALD_SBC_SOURCES
    ${CMAKE_CURRENT_LIST_DIR}/sbc.c
)

# The audio source: stream set-up and media packets (audio/source.h). It reads service
# records and capabilities with the core's reader (core/reader.c, core/sdp_data.c).
set(HARALD_AUDIO_SOURCES
    ${CMAKE_CURRENT_LIST_DIR}/acceptor.c
    ${CMAKE_CURRENT_LIST_DIR}/channel.c
    ${CMAKE_CURRENT_LIST_DIR}/codec.c
    ${CMAKE_CURRENT_LIST_DIR}/initiator.c
    ${CMAKE_CURRENT_LIST_DIR}/media.c
    ${CMAKE_CURRENT_LIST_DIR}/record.c
    ${CMAKE_CURRENT_LIST_DIR}/signal.c
    ${CMAKE_CURRENT_LIST_DIR}/source.c
    ${CMAKE_CURRENT_LIST_DIR}/stream.c
    ${CMAKE_CURRENT_LIST_DIR}/../core/reader.c
    ${CMAKE_CURRENT_LIST_DIR}/../core/sdp_data.c
)

# The player: sound to media packets (audio/player.h). It needs both lists above.
set(HARALD_PLAYER_SOURCES
    ${CMAKE_CURRENT_LIST_DIR}/player.c
)

# Who is told of what: the service's subscribers (audio/notify.h).
set(HARALD_NOTIFY_SOURCES
    ${CMAKE_CURRENT_LIST_DIR}/notify.c
)

# When the sink's battery level is read (audio/battery.h).
set(HARALD_BATTERY_SOURCES
    ${CMAKE_CURRENT_LIST_DIR}/battery.c
)
