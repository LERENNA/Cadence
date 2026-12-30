# Cadence 2: alternative UI (framepacer-style). Shares the engine, session/watcher code and
# profiles with Cadence v1 (src/app), which is left unchanged.
add_executable(cadence2_app WIN32
  main.cpp app2.cpp widgets.cpp diag.cpp
  ${CMAKE_SOURCE_DIR}/src/app/session.cpp
  cadence2.rc ${CMAKE_SOURCE_DIR}/src/app/cadence.manifest)
set_target_properties(cadence2_app PROPERTIES OUTPUT_NAME cadence2)
target_include_directories(cadence2_app PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_SOURCE_DIR}/src/app)
target_link_libraries(cadence2_app PRIVATE imgui cadence_win cadence_core d3d11 dxgi dwmapi)
target_compile_definitions(cadence2_app PRIVATE _CRT_SECURE_NO_WARNINGS)
