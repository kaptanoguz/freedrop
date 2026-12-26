cmake_minimum_required(VERSION 3.20)
project(nekodrop_linux_awdl C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_EXTENSIONS ON)

set(WINAWDL "${CMAKE_CURRENT_SOURCE_DIR}/../third_party/winawdl")
set(OWL "${WINAWDL}/upstream/owl")
set(UPSTREAM "${CMAKE_CURRENT_SOURCE_DIR}/../third_party/nekodrop")

add_library(radiotap STATIC "${OWL}/radiotap/radiotap.c")
target_include_directories(radiotap PUBLIC "${OWL}/radiotap")

set(OWL_SOURCES
  log state election sync channel schedule tx rx frame crc32 wire
  peers version hashmap siphash24 circular_buffer
)
list(TRANSFORM OWL_SOURCES PREPEND "${OWL}/src/")
list(TRANSFORM OWL_SOURCES APPEND ".c")

add_library(awdl STATIC ${OWL_SOURCES})
target_include_directories(awdl PUBLIC
  "${CMAKE_CURRENT_SOURCE_DIR}/compat"
  "${OWL}/src"
  "${OWL}/radiotap"
  "${OWL}/daemon"
  "${WINAWDL}/awdl/win"
  "${UPSTREAM}/radiocommon/include"
)
target_link_libraries(awdl PUBLIC radiotap)

add_executable(awdld
  "${OWL}/daemon/core.c"
  "${WINAWDL}/awdl/win/frame_fixup.c"
  src/io_linux.c
  src/netutils_linux.c
  src/main_linux.c
)
target_include_directories(awdld PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}/compat"
  "${OWL}/src"
  "${OWL}/radiotap"
  "${OWL}/daemon"
  "${WINAWDL}/awdl/win"
  "${UPSTREAM}/radiocommon/include"
)
target_link_libraries(awdld PRIVATE awdl ev pthread m)
