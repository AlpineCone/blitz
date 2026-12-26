add_library(blitzTestSupport STATIC
    support/damage.cpp
    support/expectations.cpp
    support/test.cpp
)
target_include_directories(blitzTestSupport PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(blitzTestSupport PUBLIC blitz::blitz PRIVATE blitzOptions)

# Adds one test program per module, so that ctest can run them side by side.
function(blitzAddTest name)
    add_executable(${name} ${ARGN})
    target_link_libraries(${name} PRIVATE blitzTestSupport blitzOptions)
    add_test(NAME ${name} COMMAND ${name})
endfunction()

blitzAddTest(baseTests
    base/arenaTests.cpp
    base/diagnosticsTests.cpp
    base/hashMapTests.cpp
    base/smallVectorTests.cpp
    base/stringInternerTests.cpp
    base/threadPoolTests.cpp
)
blitzAddTest(lilTests
    lil/evaluateTests.cpp
    lil/programTests.cpp
    lil/structureTests.cpp
)
blitzAddTest(lilRandomTests lil/randomTests.cpp)
blitzAddTest(lilDamageTests lil/damageTests.cpp)
target_compile_definitions(lilDamageTests PRIVATE BLITZ_TEST_FOLDER="${CMAKE_CURRENT_SOURCE_DIR}")
target_compile_definitions(lilTests PRIVATE BLITZ_TEST_FOLDER="${CMAKE_CURRENT_SOURCE_DIR}")
blitzAddTest(hilTests hil/builderTests.cpp hil/programTests.cpp native/nativeProgram.cpp)
target_compile_definitions(hilTests PRIVATE BLITZ_TEST_FOLDER="${CMAKE_CURRENT_SOURCE_DIR}")
blitzAddTest(hilDamageTests hil/damageTests.cpp)
target_compile_definitions(hilDamageTests PRIVATE BLITZ_TEST_FOLDER="${CMAKE_CURRENT_SOURCE_DIR}")
blitzAddTest(wideIntTests base/wideIntTests.cpp)
blitzAddTest(floatTests base/floatValueTests.cpp)
blitzAddTest(floatTextTests base/floatTextTests.cpp)
blitzAddTest(targetTests target/targetTests.cpp)
blitzAddTest(typeTests types/typeTests.cpp)

# The float tests change the rounding mode of the processor.
if(MSVC)
    target_compile_options(floatTests PRIVATE /fp:strict)
else()
    target_compile_options(floatTests PRIVATE -frounding-math -ffp-contract=off)
endif()
blitzAddTest(x86EncoderTests x86/encoderTests.cpp)
target_include_directories(x86EncoderTests PRIVATE ${PROJECT_SOURCE_DIR}/src)
target_compile_definitions(x86EncoderTests PRIVATE
    BLITZ_TEST_FOLDER="${CMAKE_CURRENT_SOURCE_DIR}"
    BLITZ_ENCODINGS_OUTPUT="${CMAKE_CURRENT_BINARY_DIR}/encodings.txt"
)
blitzAddTest(nativeTests native/nativeProgram.cpp native/programTests.cpp)
target_compile_definitions(nativeTests PRIVATE BLITZ_TEST_FOLDER="${CMAKE_CURRENT_SOURCE_DIR}")
blitzAddTest(nativeRandomTests native/nativeProgram.cpp native/randomTests.cpp)

# The interface tests link object files from Blitz with C++ code, so this machine has to be one
# that Blitz compiles for.
if(TARGET blitzTool AND CMAKE_SYSTEM_NAME STREQUAL "Linux" AND
   CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64)$")
    function(blitzAddInterfaceTest name program tests)
        set(object ${CMAKE_CURRENT_BINARY_DIR}/${name}.o)
        add_custom_command(
            OUTPUT ${object}
            COMMAND blitzTool build ${CMAKE_CURRENT_SOURCE_DIR}/${program} -c -o ${object}
            DEPENDS blitzTool ${program}
            VERBATIM
        )
        blitzAddTest(${name} ${tests} ${object})
    endfunction()

    blitzAddInterfaceTest(nativeInterfaceTests native/interface.lil native/interfaceTests.cpp)
    blitzAddInterfaceTest(hilInterfaceTests hil/interface.hil hil/interfaceTests.cpp)
    blitzAddTest(nativeWideInterfaceTests native/wideInterfaceTests.cpp)
    # Compilers mention that the convention for large vectors depends on the processor.
    set_source_files_properties(native/wideInterfaceTests.cpp PROPERTIES COMPILE_OPTIONS
        "-Wno-psabi;$<$<CXX_COMPILER_ID:Clang>:-Wno-bit-int-extension>")
    add_test(NAME frontendExample COMMAND frontendExample)
    set_tests_properties(frontendExample PROPERTIES
                         PASS_REGULAR_EXPRESSION "In memory, the sum is 60\\.")
endif()
blitzAddTest(linkTests link/linkTests.cpp native/nativeProgram.cpp)
target_include_directories(linkTests PRIVATE ${PROJECT_SOURCE_DIR}/src)
blitzAddTest(jitTests driver/jitTests.cpp)

if(TARGET blitzTool AND CMAKE_SYSTEM_NAME STREQUAL "Linux" AND
   CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64)$")
    include(linkedPrograms.cmake)
endif()
