# Platform specific image formats tests.
#
# The source images are random data images (pseudo random generator), small
# crafted headers + random data, images from the test data archive or images
# built by the file system generators.
#
# roundtrip : source image -> format writer               -> must be identical to the source image.
#             source image -> HFE (or other) -> format writer -> must be identical to the source image.
# convback  : source image -> format writer -> back to the source format -> must be identical to the source image.

rm -f RT_* CB_* convert_formats_res.txt convert_formats.log

check()
{
	if cmp -s "$1" "$2"
	then
		echo "OK     : $3" >> convert_formats_res.txt
	else
		echo "FAILED : $3" >> convert_formats_res.txt
	fi
}

# roundtrip [FORMAT] [SOURCE IMAGE] [INTERMEDIATE FORMAT (default : HXC_HFE)]
roundtrip()
{
	fmt=$1
	src=$2
	via=${3:-HXC_HFE}
	ext=${src##*.}

	rm -f RT_D.$ext RT_V.$ext RT_I.tmp

	./hxcfe -finput:$src -conv:$fmt -foutput:RT_D.$ext >> convert_formats.log 2>&1
	./hxcfe -finput:$src -conv:$via -foutput:RT_I.tmp >> convert_formats.log 2>&1
	./hxcfe -finput:RT_I.tmp -conv:$fmt -foutput:RT_V.$ext >> convert_formats.log 2>&1

	check RT_D.$ext $src "$fmt : $src -> $fmt"
	check RT_V.$ext $src "$fmt : $src -> $via -> $fmt"
}

# convback [SOURCE IMAGE] [FORMAT] [FORMAT EXTENSION] [SOURCE FORMAT]
convback()
{
	src=$1
	fmt=$2
	ext=$3
	srcfmt=$4
	srcext=${src##*.}

	rm -f CB.$ext CB_B.$srcext

	./hxcfe -finput:$src -conv:$fmt -foutput:CB.$ext >> convert_formats.log 2>&1
	./hxcfe -finput:CB.$ext -conv:$srcfmt -foutput:CB_B.$srcext >> convert_formats.log 2>&1

	check CB_B.$srcext $src "$fmt : $src -> $fmt -> $srcfmt"
}

# rand_img [FILE] [SIZE]
rand_img()
{
	./prand_gen -seed_str:"$1" -outfile:"$1" -out_size:$2 -type:bin 2> /dev/null
}

# fs_img [FOLDER] [FORMAT] [OUTPUT IMAGE] : image generated from a folder with the
# first 3 generated text files.
fs_img()
{
	rm -rf $1
	mkdir $1
	cp text_files/text01.txt text_files/text02.txt text_files/text03.txt $1/
	./hxcfe -finput:$1 -conv:$2 -foutput:$3 >> convert_formats.log 2>&1
	rm -rf $1
}

################################################################################
# Raw sectors images (random data)

rand_img RT_acorn_800k.adf 819200
roundtrip ACORN_ADF RT_acorn_800k.adf

rand_img RT_acorn_1600k.adf 1638400
roundtrip ACORN_ADF RT_acorn_1600k.adf

rand_img RT_amiga_hd.adf 1802240
roundtrip AMIGA_ADF RT_amiga_hd.adf

rand_img RT_ti_sssd.v9t9 92160
roundtrip TI994A_V9T9 RT_ti_sssd.v9t9

rand_img RT_ti_dsdd.v9t9 368640
roundtrip TI994A_V9T9 RT_ti_dsdd.v9t9

rand_img RT_zx_ds80.trd 655360
roundtrip ZXSPECTRUM_TRD RT_zx_ds80.trd

rand_img RT_zx_ss40.trd 163840
roundtrip ZXSPECTRUM_TRD RT_zx_ss40.trd

rand_img RT_to_ss80.fd 327680
roundtrip THOMSON_FD RT_to_ss80.fd

rand_img RT_to_ds80.fd 655360
roundtrip THOMSON_FD RT_to_ds80.fd

rand_img RT_to_sd40.fd 81920
roundtrip THOMSON_FD RT_to_sd40.fd

rand_img RT_dpx.dpx 901120
roundtrip OBERHEIM_DPX RT_dpx.dpx

rand_img RT_mirage.edm 450560
roundtrip ENSONIQ_EDM RT_mirage.edm

rand_img RT_emu2.emuiifd 573440
roundtrip EMULATORII RT_emu2.emuiifd

rand_img RT_emu1.emufd 125440
roundtrip EMULATORI RT_emu1.emufd

rand_img RT_lynx_ss40.ldf 204800
roundtrip CAMPUTERSLYNX RT_lynx_ss40.ldf

rand_img RT_lynx_ds80.ldf 819200
roundtrip CAMPUTERSLYNX RT_lynx_ds80.ldf

rand_img RT_arburg.arburgfd 409600
roundtrip ARBURG RT_arburg.arburgfd

rand_img RT_st_11s.st 901120
roundtrip ATARIST_ST RT_st_11s.st

# Hard sectored disks : the HFE v1 format doesn't keep the sectors index pulses -> HFE v3.
rand_img RT_northstar_ds.nsi 179200
roundtrip NORTHSTAR RT_northstar_ds.nsi HXC_HFEV3

rand_img RT_northstar_ds2.nsi 358400
roundtrip NORTHSTAR RT_northstar_ds2.nsi HXC_HFEV3

rand_img RT_heathkit.h8d 102400
roundtrip HEATHKIT RT_heathkit.h8d HXC_HFEV3

# H17 : the H17 files contain the creation date -> check through the H8D format.
./hxcfe -finput:RT_heathkit.h8d -conv:H17_HEATHKIT -foutput:RT_heathkit.h17 >> convert_formats.log 2>&1
./hxcfe -finput:RT_heathkit.h17 -conv:HXC_HFEV3 -foutput:RT_heathkit_h17.hfe >> convert_formats.log 2>&1
./hxcfe -finput:RT_heathkit_h17.hfe -conv:H17_HEATHKIT -foutput:RT_heathkit_2.h17 >> convert_formats.log 2>&1
./hxcfe -finput:RT_heathkit_2.h17 -conv:HEATHKIT -foutput:RT_heathkit_2.h8d >> convert_formats.log 2>&1
check RT_heathkit_2.h8d RT_heathkit.h8d "H17_HEATHKIT : RT_heathkit.h8d -> H17_HEATHKIT -> HXC_HFEV3 -> H17_HEATHKIT -> HEATHKIT"

################################################################################
# Images with headers (crafted header + random data)

# Atari ST DIM : 80 tracks, 2 sides, 11 sectors
./hxcfe -finput:RT_st_11s.st -conv:ATARIST_DIM -foutput:RT_st_11s.dim >> convert_formats.log 2>&1
roundtrip ATARIST_DIM RT_st_11s.dim
convback RT_st_11s.st ATARIST_DIM dim ATARIST_ST

# Speccy DOS SDD : "TRKY2" boot sector signature, DD, 80 tracks, 2 sides, 16 sectors
rand_img RT_speccydos.sdd 655360
printf 'TRKY2\0\0\0\0\0\0\0\0\000\320\020' | dd of=RT_speccydos.sdd conv=notrunc 2> /dev/null
roundtrip SPECCYDOS_SDD RT_speccydos.sdd

# X68000 DIM : 2HD (77 cylinders, 2 sides, 8 x 1024 bytes sectors), 256 bytes header
{
	printf '\000'
	for i in $(seq 154); do printf '\001'; done
	for i in $(seq 16); do printf '\000'; done
	printf 'DIFC HEADER  '
	for i in $(seq 70); do printf '\000'; done
	printf '\026\000'
} > RT_x68k.dim
rand_img RT_x68k.bin 1261568
cat RT_x68k.bin >> RT_x68k.dim
roundtrip X68000_DIM RT_x68k.dim

# Atari 8-bit ATR : single density (720 x 128 bytes)
printf '\226\002\200\026\200\000\000\000\000\000\000\000\000\000\000\000' > RT_atari_sd.atr
rand_img RT_atari_sd.bin 92160
cat RT_atari_sd.bin >> RT_atari_sd.atr
roundtrip ATARI_ATR RT_atari_sd.atr

# Atari 8-bit ATR : double density (3 x 128 + 717 x 256 bytes)
printf '\226\002\350\054\000\001\000\000\000\000\000\000\000\000\000\000' > RT_atari_dd.atr
rand_img RT_atari_dd.bin 183936
cat RT_atari_dd.bin >> RT_atari_dd.atr
roundtrip ATARI_ATR RT_atari_dd.atr

################################################################################
# Test data archive images

roundtrip DRAGON3264_VDK hbd.vdk
roundtrip ACORN_ADF Acorn_Horizon.adf

# Apple II : DOS 3.3 disk -> NIB / PO / 2MG / WOZ / A2R -> DO
convback Apple_DOS_3_3_January_1983.do APPLE2_NIB nib APPLE2_DO
convback Apple_DOS_3_3_January_1983.do APPLE2_PO po APPLE2_DO
convback Apple_DOS_3_3_January_1983.do APPLE2_2MG 2mg APPLE2_DO
convback Apple_DOS_3_3_January_1983.do APPLEII_WOZ woz APPLE2_DO
convback Apple_DOS_3_3_January_1983.do A2R_FLUX_STREAM a2r APPLE2_DO

################################################################################
# File system generator images

fs_img RT_flex.flexfs FLEX_DSK RT_flex.dsk
roundtrip FLEX_DSK RT_flex.dsk

fs_img RT_lif.liffs HP_LIF RT_lif.lif
roundtrip HP_LIF RT_lif.lif

fs_img RT_thomson.thomsonfs THOMSON_FD RT_thomson.fd
roundtrip THOMSON_FD RT_thomson.fd

fs_img RT_ensoniq.ensoniqfs ENSONIQ_EDE RT_ensoniq.ede
roundtrip ENSONIQ_EDE RT_ensoniq.ede

################################################################################

cat convert_formats_res.txt

export success_cnt=`cat convert_formats_res.txt | grep "^OK" | wc -l`

echo Convert formats success count : $success_cnt

if [ "$success_cnt" -ne "71" ]
then
	echo "CONVERT_FORMATS : FAILED" >> tests_results.txt
	echo "One or more tests have failed !";
	exit 2
fi

echo "CONVERT_FORMATS : SUCCESS" >> tests_results.txt
echo "All convert formats tests succeeded !";

exit 0
