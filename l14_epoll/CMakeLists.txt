add_executable(l14_server server.c protocol.c config.c logger.c)
target_link_libraries(l14_server PRIVATE ofdm_threadpool ofdm_ber)

add_executable(l14_client client.c)
