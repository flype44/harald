# SPDX-License-Identifier: MPL-2.0
#
# The core's sources: the one list that the library, the logic programs and the native
# build all compile, so no tested code can differ from shipped code.

set(HARALD_CORE_SOURCES
    ${CMAKE_CURRENT_LIST_DIR}/acl.c
    ${CMAKE_CURRENT_LIST_DIR}/aes.c
    ${CMAKE_CURRENT_LIST_DIR}/att.c
    ${CMAKE_CURRENT_LIST_DIR}/bringup.c
    ${CMAKE_CURRENT_LIST_DIR}/btsnoop.c
    ${CMAKE_CURRENT_LIST_DIR}/command.c
    ${CMAKE_CURRENT_LIST_DIR}/core.c
    ${CMAKE_CURRENT_LIST_DIR}/discovery.c
    ${CMAKE_CURRENT_LIST_DIR}/gatt.c
    ${CMAKE_CURRENT_LIST_DIR}/l2cap.c
    ${CMAKE_CURRENT_LIST_DIR}/l2cap_le.c
    ${CMAKE_CURRENT_LIST_DIR}/le.c
    ${CMAKE_CURRENT_LIST_DIR}/link.c
    ${CMAKE_CURRENT_LIST_DIR}/reader.c
    ${CMAKE_CURRENT_LIST_DIR}/sdp.c
    ${CMAKE_CURRENT_LIST_DIR}/sdp_data.c
    ${CMAKE_CURRENT_LIST_DIR}/sdp_server.c
    ${CMAKE_CURRENT_LIST_DIR}/security.c
    ${CMAKE_CURRENT_LIST_DIR}/setup_broadcom.c
    ${CMAKE_CURRENT_LIST_DIR}/setup_realtek.c
    ${CMAKE_CURRENT_LIST_DIR}/smp.c
    ${CMAKE_CURRENT_LIST_DIR}/smp_crypto.c
    ${CMAKE_CURRENT_LIST_DIR}/timer.c
)

# What every build of our own C is warned about.
set(HARALD_WARNINGS
    -Wall
    -Wextra
    -Werror
    -Wconversion
    -Wsign-conversion
    -Wshadow
    -Wmissing-prototypes
    -Wstrict-prototypes
)
