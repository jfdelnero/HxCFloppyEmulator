# Put the generated files to a disk image.
# $1 : disk image, $2 : number of files, $3 : files extension (default : txt)

ext=${3:-txt}

cp ./text_files/text*.$ext .
cp ./text_files/md5.txt .

./hxcfe -finput:$1 -list || exit 1

num=1
while [ "$num" -le "$2" ]; do

	foo=$(printf "%02d" $num)
	./hxcfe -finput:$1 -putfile:text$foo.$ext

	num=$((num + 1))
done
