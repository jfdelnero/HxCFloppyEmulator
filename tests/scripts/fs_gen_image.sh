# Generate a disk image from a host folder with a file system generator loader
# (*.amigados, *.fat720, *.cpcfs, *.korgdss1fs... folders).
# $1 : source folder, $2 : output image (HFE)

rm -f "$2"

./hxcfe -finput:$1 -conv:HXC_HFE -foutput:$2

if [ ! -f "$2" ]; then

	echo "RESULT -> $1 : Image generation failed !"
	echo "GEN_IMAGE $1 : FAILED" >> tests_results.txt
	exit 1
fi

exit 0
