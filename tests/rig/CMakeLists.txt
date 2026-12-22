# SPDX-License-Identifier: MPL-2.0
#
# The hardware tier's rigs (tests/README.md): programs for the Amiga that print the suite's
# grammar. Built with everything else, never installed.

add_executable(HciTest HciTest.c)
target_compile_options(HciTest PRIVATE -O2 ${HARALD_WARNINGS})
target_link_options(HciTest PRIVATE -s)
target_link_libraries(HciTest PRIVATE harald_headers Emu68Common::kv)

add_executable(AhiTone AhiTone.c)
target_compile_options(AhiTone PRIVATE -O2 ${HARALD_WARNINGS})
target_link_options(AhiTone PRIVATE -s)

add_executable(LockWho LockWho.c)
target_compile_options(LockWho PRIVATE -O2 ${HARALD_WARNINGS})
target_link_options(LockWho PRIVATE -s)

add_executable(DtDump DtDump.c)
target_compile_options(DtDump PRIVATE -O2 ${HARALD_WARNINGS})
target_link_options(DtDump PRIVATE -s)
target_link_libraries(DtDump PRIVATE Emu68Common::common)

add_executable(PinPeek PinPeek.c)
target_compile_options(PinPeek PRIVATE -O2 ${HARALD_WARNINGS})
target_link_options(PinPeek PRIVATE -s)
target_link_libraries(PinPeek PRIVATE Emu68Common::common)

add_executable(AudioWatch AudioWatch.c ${PROJECT_SOURCE_DIR}/audio/control.c)
target_compile_options(AudioWatch PRIVATE -O2 ${HARALD_WARNINGS})
target_link_options(AudioWatch PRIVATE -s)
target_include_directories(AudioWatch PRIVATE ${PROJECT_SOURCE_DIR})
