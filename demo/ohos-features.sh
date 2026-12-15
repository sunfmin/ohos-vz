#!/bin/sh
# Tour of OpenHarmony userspace pieces that a stock Linux distro does not have.
# Runs inside the guest; each section is marked with "### name".
sec() { echo; echo "### $1"; }
cap() { "$@" 2>&1 | head -n "${N:-15}"; }

sec "1. init: services declared in JSON .cfg files, not shell scripts or systemd units"
ls /system/etc/init/*.cfg | wc -l
cap sed -n '1,40p' /system/etc/init/samgr_standard.cfg

sec "2. begetctl: init's control tool (service state, sandbox, boot chart)"
N=12 cap begetctl dump_service all
N=8 cap begetctl service_control stop time_service
N=4 cap begetctl dump_service time_service
N=4 cap begetctl service_control start time_service

sec "3. Parameter service: typed, permissioned system properties with wait/watch"
N=12 cap param ls const.product
cap param get bootevent.boot.completed
N=10 cap param ls bootevent

sec "4. samgr: System Abilities, the binder-backed service registry everything talks through"
N=40 cap hidumper -ls

sec "5. hidumper: one dump interface for every System Ability"
N=25 cap hidumper -s WindowManagerService -a -a
N=15 cap hidumper --mem 1

sec "6. hilog: kernel-buffered structured log with domains, levels and private-field masking"
N=12 cap hilog -x -z 12
N=6 cap hilog -g

sec "7. Bundle manager (bm): apps are signed HAP bundles, not packages in /usr"
N=30 cap bm dump -a

sec "8. AccessToken: every process carries a token id the kernel tracks; permissions hang off it"
N=20 cap atm dump -t
ls -l /dev/access_token_id

sec "9. Ability manager (aa): start an app's Ability by bundle + ability name"
N=10 cap aa start -b com.ohos.settings -a com.ohos.settings.MainAbility
sleep 3
N=30 cap aa dump -a

sec "10. Per-app sandboxes and encryption levels (el1 device, el2 after user unlock, ...)"
ls /data/app
ls /data/app/el2/100/base | head -10

sec "11. HDF: drivers as hosts and services, loaded from HCS config, with HDI interfaces"
ls /dev | grep -i -E 'hdf|dev_mgr' | head
ls /vendor/etc/hdfconfig 2>/dev/null | head
N=15 cap hidumper -s HdfDeviceServiceManager

sec "12. Distributed file system (hmdfs) and sharefs mounts"
mount | grep -E 'hmdfs|sharefs' | head -8

sec "13. appspawn: apps fork from a warmed-up ArkTS runtime, each in its own sandbox"
ps -A -o PID,USER,NAME | grep -E 'appspawn|com\.ohos' | head -12
