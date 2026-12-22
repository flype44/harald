# SPDX-License-Identifier: MPL-2.0
#
# The logic programs: the core's own sources as m68k programs for vamos (tests/README.md).
# tests/host/CMakeLists.txt builds the same programs for the development host.

emu68_logic_program(LogicCore
    SOURCES core.c ${HARALD_CORE_SOURCES}
    INCLUDES ${PROJECT_SOURCE_DIR}
    OPTIONS ${HARALD_WARNINGS})

emu68_logic_program(LogicBonds
    SOURCES bonds.c ${PROJECT_SOURCE_DIR}/library/bonds.c ${PROJECT_SOURCE_DIR}/core/reader.c
    INCLUDES ${PROJECT_SOURCE_DIR}
    OPTIONS ${HARALD_WARNINGS})

# The HID host (hid/sources.cmake) with the report descriptor parser of the submodule.
include(${PROJECT_SOURCE_DIR}/hid/sources.cmake)
include(${PROJECT_SOURCE_DIR}/external/hid-parser/sources.cmake)

emu68_logic_program(LogicHid
    SOURCES hid.c ${HARALD_HID_SOURCES} ${HID_PARSER_SOURCES}
    INCLUDES ${PROJECT_SOURCE_DIR} ${HID_PARSER_INCLUDE}
    OPTIONS ${HARALD_WARNINGS})

# The audio service's remote control (audio/remote_sources.cmake).
include(${PROJECT_SOURCE_DIR}/audio/remote_sources.cmake)

emu68_logic_program(LogicRemote
    SOURCES remote.c ${HARALD_REMOTE_SOURCES}
    INCLUDES ${PROJECT_SOURCE_DIR}
    OPTIONS ${HARALD_WARNINGS})

# The Security Manager's arithmetic (core/aes.c, core/smp_crypto.c).
emu68_logic_program(LogicCrypto
    SOURCES crypto.c ${PROJECT_SOURCE_DIR}/core/aes.c ${PROJECT_SOURCE_DIR}/core/smp_crypto.c
    INCLUDES ${PROJECT_SOURCE_DIR}
    OPTIONS ${HARALD_WARNINGS})

# The SBC encoder (audio/sbc.c).
include(${PROJECT_SOURCE_DIR}/audio/sources.cmake)
emu68_logic_program(LogicSbc
    SOURCES sbc.c ${HARALD_SBC_SOURCES}
    INCLUDES ${PROJECT_SOURCE_DIR}
    OPTIONS ${HARALD_WARNINGS})

# The audio source: stream set-up and media packets (audio/source.h).
emu68_logic_program(LogicAvdtp
    SOURCES avdtp.c ${HARALD_AUDIO_SOURCES}
    INCLUDES ${PROJECT_SOURCE_DIR}
    OPTIONS ${HARALD_WARNINGS})

# The player: sound to media packets (audio/player.c); it needs the SBC and the audio sources.
emu68_logic_program(LogicPlayer
    SOURCES player.c ${HARALD_PLAYER_SOURCES} ${HARALD_SBC_SOURCES} ${HARALD_AUDIO_SOURCES}
    INCLUDES ${PROJECT_SOURCE_DIR}
    OPTIONS ${HARALD_WARNINGS})

# What Harald's programs say of a device (tools/words.c).
emu68_logic_program(LogicWords
    SOURCES words.c ${PROJECT_SOURCE_DIR}/tools/words.c ${PROJECT_SOURCE_DIR}/prefs/listing.c
    INCLUDES ${PROJECT_SOURCE_DIR}
    OPTIONS ${HARALD_WARNINGS})

# btuart.device's portable parts: the framer and the packet ring (transport/btuart/sources.cmake).
include(${PROJECT_SOURCE_DIR}/transport/btuart/sources.cmake)
emu68_logic_program(LogicTransport
    SOURCES transport.c ${HARALD_BTUART_PORTABLE_SOURCES}
    INCLUDES ${PROJECT_SOURCE_DIR}
    OPTIONS ${HARALD_WARNINGS})

# The hands-free service's portable parts: the RFCOMM multiplexer and the Audio Gateway (hfp/sources.cmake).
include(${PROJECT_SOURCE_DIR}/hfp/sources.cmake)
set(HARALD_HFP_LOGIC_SOURCES ${HARALD_RFCOMM_SOURCES} ${HARALD_AG_SOURCES})
list(REMOVE_DUPLICATES HARALD_HFP_LOGIC_SOURCES)
emu68_logic_program(LogicHfp
    SOURCES hfp.c ${HARALD_HFP_LOGIC_SOURCES}
    INCLUDES ${PROJECT_SOURCE_DIR}
    OPTIONS ${HARALD_WARNINGS})

# What the audio service tells programs (audio/notify.c), when it reads the battery (audio/battery.c), and
# HaraldAudioCX's players (audiocx/players.c).
emu68_logic_program(LogicAudioCx
    SOURCES audiocx.c ${PROJECT_SOURCE_DIR}/audio/notify.c ${PROJECT_SOURCE_DIR}/audio/battery.c
        ${PROJECT_SOURCE_DIR}/audiocx/players.c ${PROJECT_SOURCE_DIR}/audiocx/view.c
    INCLUDES ${PROJECT_SOURCE_DIR}
    OPTIONS ${HARALD_WARNINGS})
