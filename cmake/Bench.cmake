# larp_bench (tools/larp_bench.cpp): micro-benchmarks of the hot CPU paths, against the released Rust's
# `refdiff bench` (tools/bench.sh runs the two and prints one table). A tool of its own: nothing of it is
# in larp.exe, and it is built only when asked for (`cmake --build <dir> --target larp_bench`).
if(WIN32)
  add_executable(larp_bench EXCLUDE_FROM_ALL tools/larp_bench.cpp)
  target_link_libraries(larp_bench PRIVATE larp_formats larp_hle larp_gpu larp_shader larp_pipeline larp_core)
endif()
