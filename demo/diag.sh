#!/bin/sh
echo "### whoami"; id; cat /proc/self/attr/current 2>&1; begetctl dump_service console 2>&1 | head -12
echo "### hidumper"; hidumper -ls 2>&1 | head -5; echo rc=$?
echo "### bm"; bm dump -a 2>&1 | head -5; bm dump -n com.ohos.sceneboard 2>&1 | head -5
echo "### atm"; atm dump -t 2>&1 | head -5; atm dump -h 2>&1 | head -8
echo "### apps"; ls /data/app/el1/bundle/public | head -40
echo "### hilog reasons"; hilog -x 2>/dev/null | grep -i -E 'hidumper|BundleMgr|bm |permission|verify|denied|AccessToken.*fail|Dump' | tail -25
