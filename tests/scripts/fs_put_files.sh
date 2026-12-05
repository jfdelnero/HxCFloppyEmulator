cp ./text_files/text*.txt .
cp ./text_files/md5.txt .

./hxcfe -finput:$1 -list || exit 1

num=1
while [ "$num" -le "$2" ]; do

	foo=$(printf "%02d" $num)
	./hxcfe -finput:$1 -putfile:text$foo.txt

	num=$((num + 1))
done
