set(IMGUI_DIR ${CMAKE_SOURCE_DIR}/third_party/imgui)
add_library(imgui STATIC
  ${IMGUI_DIR}/imgui.cpp
  ${IMGUI_DIR}/imgui_draw.cpp
  ${IMGUI_DIR}/imgui_tables.cpp
  ${IMGUI_DIR}/imgui_widgets.cpp
  ${IMGUI_DIR}/imgui_impl_win32.cpp
  ${IMGUI_DIR}/imgui_impl_dx11.cpp
)
target_include_directories(imgui PUBLIC ${IMGUI_DIR})
if(MSVC)
  target_compile_options(imgui PRIVATE /W0)
endif()

add_executable(cadence_app WIN32 main.cpp app.cpp session.cpp cadence.rc cadence.manifest)
set_target_properties(cadence_app PROPERTIES OUTPUT_NAME cadence-classic)
target_link_libraries(cadence_app PRIVATE imgui cadence_win cadence_core d3d11 dxgi dwmapi)
