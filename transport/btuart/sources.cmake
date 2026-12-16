# SPDX-License-Identifier: MPL-2.0
#
# btuart.device's portable sources: the one list that the device and its logic program
# compile, so no tested code can differ from shipped code.

set(HARALD_BTUART_PORTABLE_SOURCES
    ${CMAKE_CURRENT_LIST_DIR}/h4.c
    ${CMAKE_CURRENT_LIST_DIR}/ring.c
)
