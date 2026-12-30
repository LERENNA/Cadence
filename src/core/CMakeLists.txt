# Platform-independent pacing core. No Windows headers allowed here.
add_library(cadence_core STATIC
  pacer.cpp
  refresh_model.cpp
  stats.cpp
  profile.cpp
  anticheat.cpp
  bench_analysis.cpp
  record.cpp
  caps.cpp
)
target_include_directories(cadence_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/..)
