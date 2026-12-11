add_executable(ipc_bench ipc_bench.c)
target_link_libraries(ipc_bench PRIVATE ofdm_ber)

add_executable(ber_calc_c ber_calc.c)
