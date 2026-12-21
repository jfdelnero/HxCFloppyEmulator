# AddressSanitizer reports merge and summary.
# $1 : ASan logs folder (one file per process with a report), $2 : report file

rm -f "$2"

echo "AddressSanitizer report - `date`" > "$2"
echo >> "$2"

nb_files=`ls "$1" 2> /dev/null | wc -l`

if [ "$nb_files" -eq "0" ]
then
	echo "No AddressSanitizer report." >> "$2"
	echo "ASAN : No report." >> tests_results.txt
	echo "AddressSanitizer : No report."
	exit 0
fi

nb_errors=`cat "$1"/* | grep "ERROR: AddressSanitizer" | wc -l`
nb_leaks=`cat "$1"/* | grep "ERROR: LeakSanitizer" | wc -l`

echo "Processes with a report : $nb_files" >> "$2"
echo "Memory errors reports   : $nb_errors" >> "$2"
echo "Memory leaks reports    : $nb_leaks" >> "$2"
echo >> "$2"

# Unique memory errors (SUMMARY line : error type + source location)
echo "------------------------------------------------------------" >> "$2"
echo "Memory errors (count / summary) :" >> "$2"
cat "$1"/* | grep "^SUMMARY: AddressSanitizer:" | grep -v "leaked in" | sort | uniq -c | sort -rn >> "$2"
echo >> "$2"

# Unique memory leaks (first libhxcfe / hxcfe source frame of each leak)
echo "------------------------------------------------------------" >> "$2"
echo "Memory leaks (count / allocation source) :" >> "$2"
cat "$1"/* | awk '/^(Direct|Indirect) leak/ { inleak = 1; kind = $1; next }
                  inleak && /\.\.\/sources\// { sub(/^ *#[0-9]+ 0x[0-9a-f]+ in /, ""); print kind " : " $0; inleak = 0 }
                  /^$/ { inleak = 0 }' | sort | uniq -c | sort -rn >> "$2"
echo >> "$2"

# Full reports
echo "------------------------------------------------------------" >> "$2"
echo "Full reports :" >> "$2"
for i in "$1"/*
do
	echo >> "$2"
	echo "==================== $i ====================" >> "$2"
	cat "$i" >> "$2"
done

if [ "$nb_errors" -ne "0" ]
then
	echo "ASAN : FAILED ($nb_errors memory error(s), $nb_leaks leak report(s) - see run/asan_report.log)" >> tests_results.txt
else
	echo "ASAN : $nb_leaks leak report(s), no memory error (see run/asan_report.log)" >> tests_results.txt
fi

echo "AddressSanitizer : $nb_errors memory error(s), $nb_leaks leak report(s) - see run/asan_report.log"

exit 0
