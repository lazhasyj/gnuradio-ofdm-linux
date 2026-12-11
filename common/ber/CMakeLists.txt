add_library(ofdm_ber STATIC ber.c)
target_include_directories(ofdm_ber PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
