add_executable(blitzTool blitz.cpp)
set_target_properties(blitzTool PROPERTIES OUTPUT_NAME blitz)
target_link_libraries(blitzTool PRIVATE blitz::blitz blitzOptions)
