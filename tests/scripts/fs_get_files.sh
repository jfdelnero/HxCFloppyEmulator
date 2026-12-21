# Get the files back from a disk image and check them (md5).
# $1 : disk image, $2 : number of files, $3 : files extension (default : txt)
# The Ensoniq EFE files (efe extension) headers are rebuilt by the file system :
# only the files data (after the 512 bytes header) are checked.

ext=${3:-txt}

rm -f text*.$ext md5res.txt

./hxcfe -finput:$1 -list || exit 1

num=1
while [ "$num" -le "$2" ]; do

	foo=$(printf "%02d" $num)
	./hxcfe -finput:$1 -getfile:/text$foo.$ext

	num=$((num + 1))
done

echo > md5res.txt

if [ "$ext" = "efe" ]
then
	for i in text*.efe; do tail -c +513 "$i" | md5sum | sed "s/-$/$i/"; done > md5res.txt
else
	md5sum text*.$ext > md5res.txt
fi

rm -f text*.$ext

if [ ! -f "md5res.txt" ]; then

	echo "RESULT -> $1 : Test Failed ! (md5res.txt missing)"
	echo "GET_FILES $1 : FAILED (md5res.txt missing)" >> tests_results.txt
	exit 1
fi

if [ ! -f "md5.txt" ]; then

	echo "RESULT -> $1 : Test Failed ! (md5.txt missing)"
	echo "GET_FILES $1 : FAILED (md5.txt missing)" >> tests_results.txt
	exit 1
fi

DIFF=$(diff md5res.txt md5.txt)
if [ "$DIFF" != "" ]
then
	echo "RESULT -> $1 : Test Failed !"
	diff md5res.txt md5.txt
	echo "GET_FILES $1 : FAILED" >> tests_results.txt
	exit 1
else
	echo "RESULT -> $1 : Success ! :)"
	cat md5.txt
	echo "GET_FILES $1 : SUCCESS" >> tests_results.txt
	exit 0
fi
