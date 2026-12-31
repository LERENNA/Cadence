add_library(cadence_hook SHARED hook.cpp runtime.cpp reflex.cpp)
set_target_properties(cadence_hook PROPERTIES OUTPUT_NAME cadence${CADENCE_BITS} PREFIX "")
target_link_libraries(cadence_hook PRIVATE cadence_win cadence_core d3d11 dxgi dxguid)
