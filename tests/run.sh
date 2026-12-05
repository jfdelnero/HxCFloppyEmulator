gen_rand_txt()
{
	mkdir text_files
	cd text_files || exit 1

	rm *

	export fsize=5249

	num=1
	while [ "$num" -le "$1" ]; do

		foo=$(printf "%02d" $num)
		../prand_gen -seed_str:"seed_$foo" -outfile:"text$foo.txt" -out_size:$fsize 2> /dev/null || exit 1
		fsize=`expr $fsize + 3943`

		num=$((num + 1))
	done

	md5sum text*.txt > md5.txt

	cd ..
}

if [[ $PWD != */tests ]]
then
	echo "Run it from */tests/ !";
	exit -1
fi

echo Starting tests

mkdir run
cd run || exit 1

rm * -f

cp ../../build/hxcfe . || exit 1
cp ../../build/libhxcfe.so  . || exit 1
cp ../../build/libusbhxcfe.so . || exit 1

gcc ../scripts/prand_gen.c -o prand_gen -O3 || exit 1

#gen_rand_txt 99
#exit

unzip -o ../data/disks_images.zip || exit 1

rm -f tests_results.txt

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

echo

echo ------------------------------------
echo --------- Final results ------------
echo ------------------------------------

cat tests_results.txt

export success_cnt=`cat tests_results.txt | grep "SUCCESS" | wc -l`

echo Success count : $success_cnt

if [ "$success_cnt" -ne "6" ]
then
	echo "One or more tests have failed !";
	exit 2
fi

echo "All tests succeeded !";

exit 0
