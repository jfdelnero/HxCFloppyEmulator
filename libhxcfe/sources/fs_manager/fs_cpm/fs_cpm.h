#include "thirdpartylibs/libcpmfs/include/libcpmfs.h"

#define CPMFS_MAX_SECTORS 256

int cpmfs_get_config(HXCFE * hxcfe, struct cpm_fs_attr * attr, uint32_t * skew_table, int32_t * skip_cylinders);

int cpm_libGetPluginInfo(HXCFE_FSMNG * fsmng_ctx, uint32_t infotype, void * returnvalue);
