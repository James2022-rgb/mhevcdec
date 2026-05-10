cmake_minimum_required(VERSION 3.22)

# --------------------------------------------------------------------------------
# Internal variables
#

set(TARGET_NAME "mhevcdec")
set(SRC_DIR "src")

# --------------------------------------------------------------------------------
# Project
#

project(${TARGET_NAME}
  VERSION 0.1.0.0
  LANGUAGES CXX
)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED True)
if(CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
  set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -Werror=thread-safety")
endif()

# mhevcdec wraps Vulkan Video HEVC decode using mnexus, with vidsynt for
# bitstream parsing. Both targets are expected to already be defined by
# the parent build (mnexus is added by the consumer; vidsynt comes from
# mnexus when MNEXUS_ENABLE_VIDEO_CODING=ON). We do not pull them in
# ourselves -- mhevcdec is meaningful only on configurations where both
# exist.
if(NOT TARGET mnexus)
  message(FATAL_ERROR "mhevcdec: mnexus target not defined. Add mnexus before mhevcdec.")
endif()
if(NOT TARGET vidsynt)
  message(FATAL_ERROR "mhevcdec: vidsynt target not defined. Enable MNEXUS_ENABLE_VIDEO_CODING when adding mnexus.")
endif()

# --------------------------------------------------------------------------------
# project target
#

add_library(${TARGET_NAME} STATIC)
target_compile_features(${TARGET_NAME} PRIVATE cxx_std_23)

set(SOURCES_PRIVATE_ROOT_DIR "${SRC_DIR}/${TARGET_NAME}/private")
set(SOURCES_PUBLIC_ROOT_DIR  "${SRC_DIR}/${TARGET_NAME}/public")

set(SOURCES_MHEVCDEC_PUBLIC
  ${SOURCES_PUBLIC_ROOT_DIR}/hevc_decoder_configuration_record.h
  ${SOURCES_PUBLIC_ROOT_DIR}/hevc_dpb_tracker.h
  ${SOURCES_PUBLIC_ROOT_DIR}/hevc_au_parser.h
  ${SOURCES_PUBLIC_ROOT_DIR}/hevc_decode_session.h
)
source_group("Public" FILES ${SOURCES_MHEVCDEC_PUBLIC})

set(SOURCES_MHEVCDEC_PRIVATE
  ${SOURCES_PRIVATE_ROOT_DIR}/hevc_decoder_configuration_record.cpp
  ${SOURCES_PRIVATE_ROOT_DIR}/hevc_dpb_tracker.cpp
  ${SOURCES_PRIVATE_ROOT_DIR}/hevc_au_parser.cpp
  ${SOURCES_PRIVATE_ROOT_DIR}/hevc_decode_session.cpp
)
source_group("Private" FILES ${SOURCES_MHEVCDEC_PRIVATE})

target_sources(${TARGET_NAME} PRIVATE
  ${SOURCES_MHEVCDEC_PUBLIC}
  ${SOURCES_MHEVCDEC_PRIVATE}
)

target_include_directories(${TARGET_NAME} PUBLIC
  ${SRC_DIR}
)

target_include_directories(${TARGET_NAME} PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}
  ${SOURCES_PRIVATE_ROOT_DIR}
)

target_link_libraries(${TARGET_NAME} PUBLIC
  mbase
  mnexus
  # vidsynt is PUBLIC because hevc_decoder_configuration_record.h
  # exposes parsed VPS/SPS/PPS pointers (`VidsyntHevcVideoParameterSet`
  # etc.) and includes <vidsynt.h> directly. Consumers that read those
  # fields therefore see the vidsynt headers transitively.
  vidsynt
)
