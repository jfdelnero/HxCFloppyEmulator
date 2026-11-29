#define THOMSON_MAX_SECTOR_SIZE 256

int thomsonfs_check_fat(uint8_t * fat, int32_t nb_blocks);
int thomsonfs_format(uint8_t * image, int32_t tracks, int32_t sector_size, const char * name);

int thomson_libGetPluginInfo(HXCFE_FSMNG * fsmng_ctx, uint32_t infotype, void * returnvalue);
