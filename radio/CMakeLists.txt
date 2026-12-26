cmake_minimum_required(VERSION 3.20)
project(nekodrop_linux_radio CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

set(UPSTREAM "${CMAKE_CURRENT_SOURCE_DIR}/../third_party/nekodrop")

# Merge upstream headers with Linux overrides so quoted #include "tap.h" /
# "plat.h" from inside upstream headers resolve to our Linux versions.
set(MERGED_INC "${CMAKE_CURRENT_BINARY_DIR}/merged_inc")
file(MAKE_DIRECTORY "${MERGED_INC}")
file(GLOB UPSTREAM_HDRS "${UPSTREAM}/radiocommon/include/*")
foreach(hdr ${UPSTREAM_HDRS})
  get_filename_component(name "${hdr}" NAME)
  if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/include/${name}")
    file(CREATE_LINK "${CMAKE_CURRENT_SOURCE_DIR}/include/${name}" "${MERGED_INC}/${name}" SYMBOLIC)
  else()
    file(CREATE_LINK "${hdr}" "${MERGED_INC}/${name}" SYMBOLIC)
  endif()
endforeach()
file(GLOB LINUX_HDRS "${CMAKE_CURRENT_SOURCE_DIR}/include/*")
foreach(hdr ${LINUX_HDRS})
  get_filename_component(name "${hdr}" NAME)
  file(CREATE_LINK "${hdr}" "${MERGED_INC}/${name}" SYMBOLIC)
endforeach()

find_package(OpenSSL REQUIRED)
find_package(Threads REQUIRED)
find_program(RADIO_RUSTC rustc REQUIRED)

set(AIRTIME_RS "${UPSTREAM}/radiocommon/src/airtime.rs")
set(AIRTIME_OBJ "${CMAKE_CURRENT_BINARY_DIR}/airtime.o")
add_custom_command(
  OUTPUT "${AIRTIME_OBJ}"
  COMMAND "${RADIO_RUSTC}" --edition=2021 --crate-type=lib --emit=obj
    -C panic=abort -C opt-level=3 -C relocation-model=pic
    "${AIRTIME_RS}" -o "${AIRTIME_OBJ}"
  DEPENDS "${AIRTIME_RS}"
  VERBATIM
)
set_source_files_properties("${AIRTIME_OBJ}" PROPERTIES EXTERNAL_OBJECT TRUE GENERATED TRUE)

set(COMMON_OPTS
  -Wall -Wextra -Wno-address-of-packed-member -Wno-gnu-variable-sized-type-not-at-end
  -Wno-zero-length-array -Wno-unused-function -Wno-unused-parameter -Wno-missing-field-initializers
  -Wno-sign-compare -Wno-type-limits
)

add_library(radiocommon STATIC
  "${AIRTIME_OBJ}"
  src/proxy_vfio.cpp
  src/dma_vfio.cpp
  src/plat_linux.cpp
  src/ccmp_openssl.cpp
  "${UPSTREAM}/radiocommon/src/rx_reorder.cpp"
)
target_include_directories(radiocommon PUBLIC
  "${MERGED_INC}"
)
target_compile_options(radiocommon PRIVATE ${COMMON_OPTS})
target_link_libraries(radiocommon PUBLIC OpenSSL::Crypto Threads::Threads)

add_library(radiocommon_sta STATIC
  "${UPSTREAM}/radiocommon/src/wifi_sta.cpp"
  src/tap_linux.cpp
  src/crypto_openssl.cpp
  "${UPSTREAM}/radiocommon/src/wpa3.cpp"
)
target_include_directories(radiocommon_sta PUBLIC
  "${MERGED_INC}"
)
target_compile_options(radiocommon_sta PRIVATE ${COMMON_OPTS})
target_link_libraries(radiocommon_sta PUBLIC radiocommon)

set(MERGED_IWX "${CMAKE_CURRENT_BINARY_DIR}/merged_iwx")
file(MAKE_DIRECTORY "${MERGED_IWX}")
file(GLOB IWX_SRCS "${UPSTREAM}/iwxradio/src/*")
foreach(f ${IWX_SRCS})
  get_filename_component(name "${f}" NAME)
  if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/include/${name}")
    file(CREATE_LINK "${CMAKE_CURRENT_SOURCE_DIR}/include/${name}" "${MERGED_IWX}/${name}" SYMBOLIC)
  else()
    file(CREATE_LINK "${f}" "${MERGED_IWX}/${name}" SYMBOLIC)
  endif()
endforeach()

add_executable(test_sta_linux
  src/test_sta_linux.cpp
  "${MERGED_IWX}/iwx.cpp"
  "${MERGED_IWX}/iwx_sta.cpp"
  "${MERGED_IWX}/iwx_scan.cpp"
  "${MERGED_IWX}/fw.cpp"
)
target_include_directories(test_sta_linux PRIVATE
  "${MERGED_INC}"
  "${MERGED_IWX}"
  "${UPSTREAM}/iwxradio/third_party"
)
target_compile_options(test_sta_linux PRIVATE ${COMMON_OPTS})
target_link_libraries(test_sta_linux PRIVATE radiocommon_sta)

add_executable(nekodrop_radio
  src/radio_main_linux.cpp
  "${MERGED_IWX}/iwx.cpp"
  "${MERGED_IWX}/iwx_sta.cpp"
  "${MERGED_IWX}/iwx_scan.cpp"
  "${MERGED_IWX}/fw.cpp"
)
target_include_directories(nekodrop_radio PRIVATE
  "${MERGED_INC}"
  "${MERGED_IWX}"
  "${UPSTREAM}/iwxradio/third_party"
)
target_compile_options(nekodrop_radio PRIVATE ${COMMON_OPTS})
target_link_libraries(nekodrop_radio PRIVATE radiocommon_sta)
