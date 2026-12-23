#!/bin/sh
# Sample the RetroArch/Q10 process while a game loads and runs.
# Started detached with:  /bin/on -d sh /tmp/ac_sample.sh
# Stop with:              touch /tmp/ac_sample.stop
# Results:                /tmp/ac_sample.txt
OUT=/tmp/ac_sample.txt
: > $OUT
i=0
while [ ! -f /tmp/ac_sample.stop ]; do
    pid=`pidin ar 2>/dev/null | awk '/com\.emulator\.RetroArch/ && !/grep/ {print $1; exit}'`
    ts=`date +%H:%M:%S`
    if [ -n "$pid" ]; then
        echo "=== t=$ts pid=$pid" >> $OUT
        # per-thread CPU seconds, priority and state
        pidin -p $pid -F "%a %b %h %p %z %u %v %J" >> $OUT 2>&1
        # process-wide CPU/memory (one iteration, immediately)
        hogs -n -i 1 -s 1 $pid 2>/dev/null | tail -n 2 >> $OUT
        # stacks every third sample: enough to histogram, cheap enough to run
        i=`expr $i + 1`
        if [ `expr $i % 3` -eq 0 ]; then
            echo "--- stacks t=$ts" >> $OUT
            pidin -p $pid -F "%a %b %q" >> $OUT 2>&1
        fi
    else
        echo "=== t=$ts no-retroarch" >> $OUT
    fi
    sleep 0.5
done
echo "=== sampler stopped t=`date +%H:%M:%S`" >> $OUT
