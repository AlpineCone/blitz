# Compiler settings shared by the library, its tools and its tests.
add_library(blitzOptions INTERFACE)
set_target_properties(blitzOptions PROPERTIES EXPORT_NAME options)

if(MSVC)
    # CMake enables exceptions by default, which clashes with the options below.
    string(REPLACE "/EHsc" "" CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS}")
    # C4324 warns about every type that asks for a cache line of its own.
    target_compile_options(blitzOptions INTERFACE
        /W4 /wd4324 /permissive- /utf-8 /Zc:preprocessor /Zc:__cplusplus /GR- /EHs-c-)
    target_compile_definitions(blitzOptions INTERFACE _HAS_EXCEPTIONS=0 NOMINMAX WIN32_LEAN_AND_MEAN)
else()
    target_compile_options(blitzOptions INTERFACE
        -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wsign-conversion -Wnon-virtual-dtor
        -fno-exceptions -fno-rtti)
endif()

if(BLITZ_WARNINGS_AS_ERRORS)
    target_compile_options(blitzOptions INTERFACE $<IF:$<CXX_COMPILER_ID:MSVC>,/WX,-Werror>)
endif()

if(BLITZ_SANITIZE)
    set(sanitizeFlags -fsanitize=${BLITZ_SANITIZE} -fno-omit-frame-pointer -fno-sanitize-recover=all)
    target_compile_options(blitzOptions INTERFACE ${sanitizeFlags})
    target_link_options(blitzOptions INTERFACE ${sanitizeFlags})
endif()
