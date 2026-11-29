#define CPMFS_PROBE_NOTFOUND 0
#define CPMFS_PROBE_LOW      1
#define CPMFS_PROBE_HIGH     2
#define CPMFS_PROBE_DISKSPEC 3

// Find the CP/M parameters of a disk. Returns CPMFS_PROBE_NOTFOUND if the
// disk can't be probed, the confidence level otherwise.
// attr->skew_table points to skew_table if a skew is needed.
// sector_order : 0 : physical position, 1 : sector ID.
int cpmfs_probe(HXCFE * hxcfe, HXCFE_FLOPPY * fp, struct cpm_fs_attr * attr, uint32_t * skew_table, int32_t * sector_order);
