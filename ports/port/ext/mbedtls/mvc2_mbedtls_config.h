/* mvc2_mbedtls_config.h  mbedTLS for the online lobby (vita/net_mqtt.c), as naoh-ac configures it (zlib, KiddRwxSsj):
   the Vita has no BSD sockets, POSIX timing or /dev/urandom for mbedTLS to lean on, so the lobby does its own socket
   I/O and feeds it entropy from the hardware RNG (mbedtls_hardware_poll, net_mqtt.c) */
#undef MBEDTLS_NET_C
#undef MBEDTLS_TIMING_C
#undef MBEDTLS_FS_IO
#undef MBEDTLS_PSA_CRYPTO_STORAGE_C
#undef MBEDTLS_PSA_ITS_FILE_C
#define MBEDTLS_NO_PLATFORM_ENTROPY
#define MBEDTLS_ENTROPY_HARDWARE_ALT
#define MBEDTLS_PLATFORM_MS_TIME_ALT
