# larp_library(<name> <sources...>): a static library with the public include
# root and the project's warnings. Layer checks (design §2.2) come later in
# CheckLayers.cmake.
function(larp_library name)
  add_library(${name} STATIC ${ARGN})
  target_include_directories(${name} PUBLIC ${PROJECT_SOURCE_DIR}/include)
endfunction()
