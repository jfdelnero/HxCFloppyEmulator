#define QM_HEADER_SIZE 133

/* CRC table for 0x104C11DB7, bit reverse algorithm */
extern const uint32_t crc32r_table[256];
void drv_qm_update_crc( uint32_t* crc, unsigned char byte );

