cmake_minimum_required(VERSION 3.16)
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
  project(rickyos_ota_tests CXX)
  set(CMAKE_CXX_STANDARD 20)
  set(CMAKE_CXX_STANDARD_REQUIRED ON)
  set(REPO_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../..")
  enable_testing()
endif()

find_package(OpenSSL REQUIRED)
add_executable(RickyOtaTest
  RickyOtaTest.cpp
  ${REPO_ROOT}/src/network/OtaUpdater.cpp
  ${REPO_ROOT}/src/network/FirmwareBoardTag.cpp
)
target_include_directories(RickyOtaTest PRIVATE
  stubs
  ${REPO_ROOT}
  ${REPO_ROOT}/lib/JsonParser
  ${REPO_ROOT}/freeink-sdk/libs/network/JsonSax/include
)
target_compile_definitions(RickyOtaTest PRIVATE RICKYOS_PRODUCT=1 CROSSPOINT_VERSION="1.1.0-dev")
target_link_libraries(RickyOtaTest PRIVATE OpenSSL::Crypto)
target_compile_options(RickyOtaTest PRIVATE -UNDEBUG)
add_test(NAME RickyOtaTest COMMAND RickyOtaTest)

# Compile the production updater/tag for the local Waveshare product too:
# checking must remain offline and must never accept Read Pico's release feed.
add_executable(RickyWaveshareOtaTest
  RickyOtaTest.cpp
  ${REPO_ROOT}/src/network/OtaUpdater.cpp
  ${REPO_ROOT}/src/network/FirmwareBoardTag.cpp
)
target_include_directories(RickyWaveshareOtaTest PRIVATE
  stubs
  ${REPO_ROOT}
  ${REPO_ROOT}/lib/JsonParser
  ${REPO_ROOT}/freeink-sdk/libs/network/JsonSax/include
)
target_compile_definitions(RickyWaveshareOtaTest PRIVATE
  RICKYOS_PRODUCT=1 FREEINK_DEVICE_WAVESHARE_EPAPER_397=1 CROSSPOINT_VERSION="1.1.0-dev")
target_link_libraries(RickyWaveshareOtaTest PRIVATE OpenSSL::Crypto)
target_compile_options(RickyWaveshareOtaTest PRIVATE -UNDEBUG)
add_test(NAME RickyWaveshareOtaTest COMMAND RickyWaveshareOtaTest)

add_executable(HttpDownloaderTrustTest
  HttpDownloaderTrustTest.cpp
  ${REPO_ROOT}/src/network/HttpDownloader.cpp
)
target_include_directories(HttpDownloaderTrustTest PRIVATE stubs ${REPO_ROOT})
target_compile_definitions(HttpDownloaderTrustTest PRIVATE RICKYOS_PRODUCT=1 CROSSPOINT_VERSION="1.1.0-dev")
target_compile_options(HttpDownloaderTrustTest PRIVATE -UNDEBUG)
add_test(NAME HttpDownloaderTrustTest COMMAND HttpDownloaderTrustTest)
