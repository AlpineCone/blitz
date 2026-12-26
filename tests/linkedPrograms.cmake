# Programs in C and C++ that Blitz links instead of the linker of the system. Compilers look for
# a program with the name `ld` in the folder that they get with `-B`.
enable_language(C)
set(linkerFolder ${CMAKE_CURRENT_BINARY_DIR}/linker)
add_custom_command(
    OUTPUT ${linkerFolder}/ld
    COMMAND ${CMAKE_COMMAND} -E make_directory ${linkerFolder}
    COMMAND ${CMAKE_COMMAND} -E create_symlink $<TARGET_FILE:blitzTool> ${linkerFolder}/ld
    VERBATIM
)
add_custom_target(blitzLinker DEPENDS blitzTool ${linkerFolder}/ld)

# Links a target with Blitz, and again whenever Blitz changes.
function(blitzLink name)
    add_dependencies(${name} blitzLinker)
    target_link_options(${name} PRIVATE -B${linkerFolder})
    set_target_properties(${name} PROPERTIES LINK_DEPENDS $<TARGET_FILE:blitzTool>)
endfunction()

function(blitzAddParts name compileOptions)
    add_executable(${name}
        link/programs/errors.cpp
        link/programs/otherFile.c
        link/programs/program.c
    )
    target_compile_options(${name} PRIVATE ${compileOptions} -fcommon)
    target_link_options(${name} PRIVATE ${ARGN})
    target_link_libraries(${name} PRIVATE Threads::Threads m)
    blitzLink(${name})
    add_test(NAME ${name} COMMAND ${name})
endfunction()

blitzAddParts(linkedStatic -fno-pie -static)
blitzAddParts(linkedStaticSmall "-fno-pie;-O2;-ffunction-sections;-fdata-sections"
              -static -Wl,--gc-sections -s)
blitzAddParts(linkedStaticMovable -fPIE -static-pie -Wl,--build-id)
blitzAddParts(linkedFixed -fno-pie -no-pie)
blitzAddParts(linkedMovable "-fPIE;-g;-O1" -pie)
blitzAddParts(linkedMovableSmall "-fPIE;-O2;-ffunction-sections;-fdata-sections"
              -pie -Wl,--gc-sections,--export-dynamic,--build-id)

function(blitzAddLinkedLibrary name)
    add_library(${name} SHARED link/programs/library.c link/programs/libraryErrors.cpp)
    target_compile_options(${name} PRIVATE -fPIC $<$<COMPILE_LANGUAGE:C>:${ARGN}>)
    target_link_options(${name} PRIVATE
        -Wl,--version-script,${CMAKE_CURRENT_SOURCE_DIR}/link/programs/library.map)
    blitzLink(${name})
endfunction()

# The second one is only loaded while the program runs.
blitzAddLinkedLibrary(linkedLibrary -O1)
blitzAddLinkedLibrary(linkedLateLibrary -O2)

function(blitzAddLibraryUser name compileOptions)
    add_executable(${name} link/programs/usesLibrary.cpp)
    target_compile_options(${name} PRIVATE ${compileOptions})
    target_link_options(${name} PRIVATE ${ARGN})
    target_link_libraries(${name} PRIVATE linkedLibrary Threads::Threads ${CMAKE_DL_LIBS})
    blitzLink(${name})
    add_dependencies(${name} linkedLateLibrary)
    add_test(NAME ${name} COMMAND ${name} $<TARGET_FILE:linkedLateLibrary>)
endfunction()

blitzAddLibraryUser(linkedFixedUser -fno-pie -no-pie)
blitzAddLibraryUser(linkedMovableUser "-fPIE;-O2" -pie -Wl,--as-needed)

# The same files, damaged at random.
blitzAddTest(linkDamageTests link/damageTests.cpp)
target_include_directories(linkDamageTests PRIVATE ${PROJECT_SOURCE_DIR}/src)
set(damagedFiles $<TARGET_OBJECTS:linkedMovable> $<TARGET_FILE:linkedLibrary>)
target_compile_definitions(linkDamageTests PRIVATE
    "BLITZ_TEST_OBJECTS=\"$<JOIN:${damagedFiles},|>\"")
add_dependencies(linkDamageTests linkedMovable linkedLibrary)
