add_executable(rtssctl rtssctl.cpp)
target_link_libraries(rtssctl PRIVATE advapi32)
target_compile_definitions(rtssctl PRIVATE _CRT_SECURE_NO_WARNINGS)
