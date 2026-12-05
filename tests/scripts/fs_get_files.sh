rm text*.txt md5res.txt

./hxcfe -finput:$1 -list || exit 1

num=1
while [ "$num" -le "$2" ]; do

	foo=$(printf "%02d" $num)
	./hxcfe -finput:$1 -getfile:/text$foo.txt

	num=$((num + 1))
done

echo > md5res.txt

md5sum text*.txt > md5res.txt

rm text*.txt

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
