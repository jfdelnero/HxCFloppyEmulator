rm -f *_T.ADF I018*.raw

./hxcfe -finput:$1 -foutput:I001.ADF -conv:AMIGA_ADF
./hxcfe -finput:$1 -foutput:I002.ADZ -conv:AMIGA_ADZ
./hxcfe -finput:$1 -foutput:I003.HFE -conv:HXC_HFEV3
./hxcfe -finput:$1 -foutput:I004.HFE -conv:HXC_HFE
./hxcfe -finput:$1 -foutput:I005.AFI -conv:HXC_AFI
./hxcfe -finput:$1 -foutput:I006.SCP -conv:SCP_FLUX_STREAM
./hxcfe -finput:$1 -foutput:I007.HFE -conv:HXC_STREAMHFE
./hxcfe -finput:$1 -foutput:I008.MFM -conv:HXCMFM_IMG
./hxcfe -finput:$1 -foutput:I009.IPF -conv:SPS_IPF
./hxcfe -finput:$1 -foutput:I010.STW -conv:ATARIST_STW
./hxcfe -finput:$1 -foutput:I011.86F -conv:PC_86F
./hxcfe -finput:$1 -foutput:I012.VTR -conv:VTR_IMG
./hxcfe -finput:$1 -foutput:I013.FDX -conv:FDX68_FDX
./hxcfe -finput:$1 -foutput:I014.MFI -conv:MAME_MFI
./hxcfe -finput:$1 -foutput:I015.DFI -conv:DFI_FLUX_STREAM
./hxcfe -finput:$1 -foutput:I016.A2R -conv:A2R_FLUX_STREAM
./hxcfe -finput:$1 -foutput:I017.QD  -conv:HXC_QD
./hxcfe -finput:$1 -foutput:I018.raw -conv:KRYOFLUXSTREAM

#./hxcfe -finput:$1 -foutput:I009.XML -conv:GENERIC_XML

./hxcfe -finput:I001.ADF -foutput:I001_T.ADF -conv:RAW_LOADER
./hxcfe -finput:I002.ADZ -foutput:I002_T.ADF -conv:RAW_LOADER
./hxcfe -finput:I003.HFE -foutput:I003_T.ADF -conv:RAW_LOADER
./hxcfe -finput:I004.HFE -foutput:I004_T.ADF -conv:RAW_LOADER
./hxcfe -finput:I005.AFI -foutput:I005_T.ADF -conv:RAW_LOADER
./hxcfe -finput:I006.SCP -foutput:I006_T.ADF -conv:RAW_LOADER
./hxcfe -finput:I007.HFE -foutput:I007_T.ADF -conv:RAW_LOADER
./hxcfe -finput:I008.MFM -foutput:I008_T.ADF -conv:RAW_LOADER
./hxcfe -finput:I009.IPF -foutput:I009_T.ADF -conv:RAW_LOADER
./hxcfe -finput:I010.STW -foutput:I010_T.ADF -conv:RAW_LOADER
./hxcfe -finput:I011.86F -foutput:I011_T.ADF -conv:RAW_LOADER
./hxcfe -finput:I012.VTR -foutput:I012_T.ADF -conv:RAW_LOADER
./hxcfe -finput:I013.FDX -foutput:I013_T.ADF -conv:RAW_LOADER
./hxcfe -finput:I014.MFI -foutput:I014_T.ADF -conv:RAW_LOADER
./hxcfe -finput:I015.DFI -foutput:I015_T.ADF -conv:RAW_LOADER
./hxcfe -finput:I016.A2R -foutput:I016_T.ADF -conv:RAW_LOADER
./hxcfe -finput:I017.QD  -foutput:I017_T.ADF -conv:RAW_LOADER
./hxcfe -finput:I01800.0.raw -foutput:I018_T.ADF -conv:RAW_LOADER

echo > convert_amiga_res.txt
echo > convert2_amiga_res.txt

for i in ./*_T.ADF; do diff -s "$i" I001_T.ADF >> convert_amiga_res.txt; done

cat convert_amiga_res.txt

export success_cnt=`cat convert_amiga_res.txt | grep "identical" | wc -l`

./hxcfe -finput:ADOS_1760kB.adz -foutput:C001.ADF -conv:RAW_LOADER
echo "2e9c78b254515902a236025ebeb718bf  C001.ADF" | md5sum -c - >> convert2_amiga_res.txt

export success_cnt2=`cat convert2_amiga_res.txt | grep ": OK" | wc -l`

export total_success=$(echo $(( $success_cnt + $success_cnt2 )))
echo Convert success count : $total_success

if [ "$total_success" -ne "19" ]
then
	echo "CONVERT $1 : FAILED" >> tests_results.txt
	echo "One or more tests have failed !";
	exit 2
fi

echo "CONVERT $1 : SUCCESS" >> tests_results.txt
echo "All convert tests succeeded !";

exit 0
