cp ./text_files/text*.txt .
cp ./text_files/md5.txt .

./hxcfe -finput:$1 -list || exit 1

for ((num=1; num<=$2; num++))
do
	foo=$(printf "%02d" $num)
	./hxcfe -finput:$1 -putfile:text$foo.txt
done

