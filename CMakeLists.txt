cmake_minimum_required(VERSION 3.28)
project(Blitz VERSION 0.1.0 LANGUAGES CXX)

option(BLITZ_BUILD_TESTS "Build the Blitz tests" ${PROJECT_IS_TOP_LEVEL})
option(BLITZ_BUILD_TOOLS "Build the blitz command and the examples" ${PROJECT_IS_TOP_LEVEL})
option(BLITZ_ENABLE_CHECKS "Check internal invariants at run time" OFF)
option(BLITZ_WARNINGS_AS_ERRORS "Treat compiler warnings as errors" OFF)
set(BLITZ_SANITIZE "" CACHE STRING "Sanitizers to enable, such as address,undefined or thread")

if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU" AND CMAKE_CXX_COMPILER_VERSION VERSION_LESS 14)
    message(FATAL_ERROR "Blitz needs GCC 14 or newer")
elseif(CMAKE_CXX_COMPILER_ID STREQUAL "Clang" AND CMAKE_CXX_COMPILER_VERSION VERSION_LESS 19)
    message(FATAL_ERROR "Blitz needs Clang 19 or newer")
elseif(MSVC AND MSVC_VERSION LESS 1930)
    message(FATAL_ERROR "Blitz needs Visual Studio 2022 or newer")
endif()

set(CMAKE_CXX_SCAN_FOR_MODULES OFF)
find_package(Threads REQUIRED)
include(cmake/BlitzOptions.cmake)

add_library(blitz
    src/backend/x86/callLayout.cpp
    src/backend/x86/encoder.cpp
    src/backend/x86/fastControl.cpp
    src/backend/x86/fastFloats.cpp
    src/backend/x86/fastGenerator.cpp
    src/backend/x86/fastIntegers.cpp
    src/backend/x86/fastMemory.cpp
    src/backend/x86/fastValues.cpp
    src/backend/x86/instruction.cpp
    src/backend/x86/startup.cpp
    src/base/allocator.cpp
    src/base/arena.cpp
    src/base/assert.cpp
    src/base/decimal.cpp
    src/base/deepStack.cpp
    src/base/diagnostics.cpp
    src/base/executableMemory.cpp
    src/base/floatValue.cpp
    src/base/naturalNumber.cpp
    src/base/stringInterner.cpp
    src/base/threadPool.cpp
    src/base/wideInt.cpp
    src/base/words.cpp
    src/codegen/backend.cpp
    src/codegen/compile.cpp
    src/codegen/floatMath.cpp
    src/codegen/legalize.cpp
    src/codegen/legalizeValues.cpp
    src/codegen/livePlan.cpp
    src/codegen/runtimeFunctions.cpp
    src/codegen/splitSignature.cpp
    src/codegen/wordMath.cpp
    src/driver/build.cpp
    src/driver/jit.cpp
    src/driver/numberLibrary.cpp
    src/driver/runtimeLibrary.cpp
    src/hil/bodyParser.cpp
    src/hil/bodyPrinter.cpp
    src/hil/builder.cpp
    src/hil/builtins.cpp
    src/hil/callInterface.cpp
    src/hil/callLowering.cpp
    src/hil/constantInteger.cpp
    src/hil/expressionParser.cpp
    src/hil/expressions.cpp
    src/hil/flowLowering.cpp
    src/hil/initialValues.cpp
    src/hil/lexer.cpp
    src/hil/literals.cpp
    src/hil/memoryLowering.cpp
    src/hil/module.cpp
    src/hil/moduleLowering.cpp
    src/hil/moduleParser.cpp
    src/hil/printer.cpp
    src/hil/shapes.cpp
    src/hil/statementLowering.cpp
    src/hil/statementParser.cpp
    src/hil/statements.cpp
    src/hil/tokenCursor.cpp
    src/hil/typeParser.cpp
    src/hil/types.cpp
    src/hil/valueLowering.cpp
    src/hil/verifier.cpp
    src/lil/builder.cpp
    src/lil/controlFlow.cpp
    src/lil/evaluate.cpp
    src/lil/function.cpp
    src/lil/functionParser.cpp
    src/lil/interpreter.cpp
    src/lil/lexer.cpp
    src/lil/memory.cpp
    src/lil/module.cpp
    src/lil/moduleParser.cpp
    src/lil/operandTypes.cpp
    src/lil/operation.cpp
    src/lil/printer.cpp
    src/lil/tokenReader.cpp
    src/lil/type.cpp
    src/lil/verifier.cpp
    src/base/mappedFile.cpp
    src/link/debugSymbols.cpp
    src/link/dynamicTables.cpp
    src/link/inputFile.cpp
    src/link/inputs.cpp
    src/link/layout.cpp
    src/link/link.cpp
    src/link/linkerSymbols.cpp
    src/link/memoryImage.cpp
    src/link/problems.cpp
    src/link/references.cpp
    src/link/relocation.cpp
    src/link/resolve.cpp
    src/link/sections.cpp
    src/link/symbol.cpp
    src/link/tables.cpp
    src/link/unwind.cpp
    src/link/versionScript.cpp
    src/link/x86Relocations.cpp
    src/object/elf.cpp
    src/object/merge.cpp
    src/runtime/floats.cpp
    src/runtime/integers.cpp
    src/target/cpuFeatures.cpp
    src/target/dataLayout.cpp
    src/target/hostCpu.cpp
    src/target/target.cpp
    src/types/names.cpp
    src/types/typeLayout.cpp
    src/types/typeTable.cpp
)
add_library(blitz::blitz ALIAS blitz)
target_include_directories(blitz PUBLIC include PRIVATE src)
target_compile_features(blitz PUBLIC cxx_std_23)
target_compile_definitions(blitz PUBLIC BLITZ_ENABLE_CHECKS=$<BOOL:${BLITZ_ENABLE_CHECKS}>)
target_link_libraries(blitz PUBLIC Threads::Threads ${CMAKE_DL_LIBS} PRIVATE blitzOptions)

if(BLITZ_BUILD_TOOLS)
    add_subdirectory(tools)
    add_subdirectory(examples)
endif()

if(BLITZ_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()
