# gen_rand_txt [number of files] [first file size (default : 5249)] [size increment (default : 3943)]
# (Some file systems store the files by blocks : use sizes multiple of the block size)
gen_rand_txt()
{
	mkdir text_files
	cd text_files || exit 1

	rm -f *

	export fsize=${2:-5249}
	export fstep=${3:-3943}

	num=1
	while [ "$num" -le "$1" ]; do

		foo=$(printf "%02d" $num)
		../prand_gen -seed_str:"seed_$foo" -outfile:"text$foo.txt" -out_size:$fsize 2> /dev/null || exit 1
		fsize=`expr $fsize + $fstep`

		num=$((num + 1))
	done

	md5sum text*.txt > md5.txt

	cd ..
}

# gen_rand_efe [number of files] : Ensoniq EFE files (512 bytes header + data).
# md5.txt : md5 of the files data (the headers are rebuilt by the file system).
gen_rand_efe()
{
	mkdir text_files
	cd text_files || exit 1

	rm -f *

	export fsize=5120

	num=1
	while [ "$num" -le "$1" ]; do

		foo=$(printf "%02d" $num)
		{
			printf '\r\nEps File:       TEXT%s      Instr            \r\n\032\003' $foo
			head -c 461 /dev/zero
		} > "text$foo.efe"
		../prand_gen -seed_str:"seed_$foo" -outfile:"data.bin" -out_size:$fsize 2> /dev/null || exit 1
		cat data.bin >> "text$foo.efe"
		rm data.bin
		fsize=`expr $fsize + 4096`

		num=$((num + 1))
	done

	for i in text*.efe; do tail -c +513 "$i" | md5sum | sed "s/-$/$i/"; done > md5.txt

	cd ..
}

# fs_gen_test [file system folder extension] [number of files] [files extension]
# Disk image generated from a folder (file system generator) -> get the files back.
fs_gen_test()
{
	ext=${3:-txt}

	rm -rf ./FSGEN.$1
	mkdir ./FSGEN.$1
	cp text_files/text*.$ext ./FSGEN.$1/
	cp text_files/md5.txt .

	../scripts/fs_gen_image.sh ./FSGEN.$1 ./FSGEN_$1.hfe || exit 2
	../scripts/fs_get_files.sh ./FSGEN_$1.hfe $2 $ext || exit 2
}

# fs_put_test [file system folder extension] [number of files] [files extension]
# Blank disk image generated from an empty folder -> put the files -> get the files back.
fs_put_test()
{
	ext=${3:-txt}

	rm -rf ./FSPUT.$1
	mkdir ./FSPUT.$1

	../scripts/fs_gen_image.sh ./FSPUT.$1 ./FSPUT_$1.hfe || exit 2
	../scripts/fs_put_files.sh ./FSPUT_$1.hfe $2 $ext || exit 2
	../scripts/fs_get_files.sh ./FSPUT_$1.hfe $2 $ext || exit 2
}

# fs_test [file system folder extension] [number of files] [files extension]
fs_test()
{
	fs_gen_test $1 $2 $3
	fs_put_test $1 $2 $3
}

# Usage : ./run.sh [asan]
#
# asan : AddressSanitizer mode. hxcfe, libhxcfe and libusbhxcfe must be built with
#        the AddressSanitizer :
#
#        cd build && make clean && make DEBUG_ASAN=1 DEBUG_INFOS=1
#
#        The reports are stored in run/asan_report.log (summary + full reports).
#        The memory errors abort the tests, the memory leaks are only reported.
#        Additional AddressSanitizer options can be set with ASAN_OPTIONS.

if [[ $PWD != */tests ]]
then
	echo "Run it from */tests/ !";
	exit -1
fi

asan_mode=0
if [ "$1" = "asan" ]
then
	asan_mode=1

	for i in ../build/hxcfe ../build/libhxcfe.so
	do
		if ! grep -a -q "__asan_init" "$i"
		then
			echo "$i is not built with the AddressSanitizer !"
			echo "Build it with : cd build && make clean && make DEBUG_ASAN=1 DEBUG_INFOS=1"
			exit 1
		fi
	done
fi

echo Starting tests

mkdir run
cd run || exit 1

rm * -rf

cp ../../build/hxcfe . || exit 1
cp ../../build/libhxcfe.so  . || exit 1
cp ../../build/libusbhxcfe.so . || exit 1

gcc ../scripts/prand_gen.c -o prand_gen -O3 || exit 1

#gen_rand_txt 99
#exit

unzip -o ../data/disks_images.zip || exit 1

rm -f tests_results.txt

if [ "$asan_mode" -eq "1" ]
then
	mkdir asan_logs
	export ASAN_OPTIONS="log_path=$PWD/asan_logs/asan:detect_leaks=1${ASAN_OPTIONS:+:$ASAN_OPTIONS}"

	# The memory leaks are reported but don't change the hxcfe exit code.
	export LSAN_OPTIONS="exitcode=0${LSAN_OPTIONS:+:$LSAN_OPTIONS}"

	# Merge the reports at the end of the tests (also if a test fails).
	trap '../scripts/asan_report.sh asan_logs asan_report.log' EXIT

	echo "AddressSanitizer mode (ASAN_OPTIONS=$ASAN_OPTIONS LSAN_OPTIONS=$LSAN_OPTIONS)"
fi

echo Program and data files in place.

echo ------------------------------------
echo ------- Starting the tests ! -------
echo ------------------------------------

gen_rand_txt 18 || exit 1

../scripts/fs_put_files.sh ./FAT_720kB.hfe 18 || exit 2
../scripts/fs_get_files.sh ./FAT_720kB.hfe 18 || exit 2


gen_rand_txt 25 || exit 1

../scripts/fs_put_files.sh ./FAT_1440kB.hfe 25 || exit 2
../scripts/fs_get_files.sh ./FAT_1440kB.hfe 25 || exit 2

gen_rand_txt 19 || exit 1

../scripts/fs_put_files.sh ./ADOS_880kB.hfe 19 || exit 2
../scripts/fs_get_files.sh ./ADOS_880kB.hfe 19 || exit 2

gen_rand_txt 19 || exit 1

../scripts/fs_put_files.sh ./ADOS_880kB.adf 19 || exit 2
../scripts/fs_get_files.sh ./ADOS_880kB.adf 19 || exit 2

gen_rand_txt 18 || exit 1

../scripts/fs_put_files.sh ./FAT_720kB.hfe 18 || exit 2
../scripts/convert.sh      ./FAT_720kB.hfe || exit 2

gen_rand_txt 19 || exit 1

../scripts/fs_put_files.sh  ./ADOS_880kB.hfe 19 || exit 2
../scripts/convert_amiga.sh ./ADOS_880kB.hfe || exit 2

gen_rand_txt 3 || exit 1

../scripts/convert_formats.sh || exit 2

# File systems generators, put and get files tests.

gen_rand_txt 18 || exit 1
fs_test fat720 18

gen_rand_txt 19 || exit 1
fs_test amigados 19

gen_rand_txt 6 5248 3968 || exit 1
fs_test cpcfs 6

gen_rand_txt 8 5248 3968 || exit 1
fs_test cpmfs 8

gen_rand_txt 15 5292 4032 || exit 1
fs_test flexfs 15

gen_rand_txt 15 5376 3840 || exit 1
fs_test liffs 15

gen_rand_txt 8 || exit 1
fs_test thomsonfs 8

gen_rand_txt 5 || exit 1
fs_test prodosfs 5
fs_test dos33fs 5

gen_rand_txt 20 || exit 1
fs_test akaifs 20

gen_rand_efe 12 || exit 1
fs_test ensoniqfs 12 efe

gen_rand_txt 8 || exit 1
fs_test irmx86fs 8

gen_rand_txt 12 5120 4096 || exit 1
fs_test korgdss1fs 12

echo

if [ "$asan_mode" -eq "1" ]
then
	trap - EXIT
	../scripts/asan_report.sh asan_logs asan_report.log
fi

echo ------------------------------------
echo --------- Final results ------------
echo ------------------------------------

cat tests_results.txt

export success_cnt=`cat tests_results.txt | grep "SUCCESS" | wc -l`

echo Success count : $success_cnt

if [ "$success_cnt" -ne "33" ]
then
	echo "One or more tests have failed !";
	exit 2
fi

echo "All tests succeeded !";

exit 0
