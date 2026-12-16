# harald.library: the client interface and the stack process (LIBS:).

# SFD -> clib/inline/pragmas/proto headers and the FD file, for the tools here and for clients.
set(HARALD_GENERATED_INCLUDE_DIR ${CMAKE_CURRENT_BINARY_DIR}/generated/include)
set(HARALD_GENERATED_FD_DIR ${CMAKE_CURRENT_BINARY_DIR}/generated/FD)
emu68_sfd_headers(harald_sfd_headers ALL
    OUTPUT_DIR ${HARALD_GENERATED_INCLUDE_DIR}
    FD_DIR ${HARALD_GENERATED_FD_DIR}
    SFD ${CMAKE_CURRENT_SOURCE_DIR}/sfd/harald.sfd
)

# What a client of the library compiles against.
add_library(harald_headers INTERFACE)
target_include_directories(harald_headers INTERFACE
    ${PROJECT_SOURCE_DIR}/include
    ${HARALD_GENERATED_INCLUDE_DIR}
)
add_dependencies(harald_headers harald_sfd_headers)

add_executable(harald_library
    library.c
    adapter.c
    api.c
    bondfile.c
    bonds.c
    channels.c
    gatt.c
    handles.c
    pairing.c
    records.c
    services.c
    session.c
    stack.c
    trace.c
    ${HARALD_CORE_SOURCES}
)

target_compile_definitions(harald_library PRIVATE
    __NOLIBBASE__
    LIBRARY_NAME="harald.library"
    LIBRARY_IDSTRING="$VER: harald.library ${PROJECT_VERSION_MAJOR}.${PROJECT_VERSION_MINOR} ${HARALD_DATE}"
)
target_compile_options(harald_library PRIVATE ${HARALD_MODULE_COMPILE_OPTIONS})
target_link_options(harald_library PRIVATE ${HARALD_MODULE_LINK_OPTIONS})
target_include_directories(harald_library PRIVATE ${PROJECT_SOURCE_DIR} ${PROJECT_SOURCE_DIR}/include)
target_link_libraries(harald_library PRIVATE Emu68Common::common gcc)

# Layout contract (do-not-execute stub at offset 0, RT_ENDSKIP, no writable sections):
# the linker's job, see emu68-common's Emu68CommonModuleLayout.cmake.
emu68_module_layout(harald_library)

set_target_properties(harald_library PROPERTIES
    OUTPUT_NAME harald
    SUFFIX ".library"
)

install(TARGETS harald_library RUNTIME DESTINATION LIBS)
install(DIRECTORY ${PROJECT_SOURCE_DIR}/include/ DESTINATION SDK/include)
install(DIRECTORY ${HARALD_GENERATED_INCLUDE_DIR}/ DESTINATION SDK/include)
install(DIRECTORY ${HARALD_GENERATED_FD_DIR}/ DESTINATION SDK/FD)
