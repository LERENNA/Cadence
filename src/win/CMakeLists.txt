add_library(cadence_win STATIC
  util.cpp
  waiter.cpp
  display.cpp
  vrr.cpp
  process.cpp
  shm.cpp
  inject.cpp
  storage.cpp
)
target_link_libraries(cadence_win PUBLIC cadence_core winmm dxgi)
target_include_directories(cadence_win PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/..)
